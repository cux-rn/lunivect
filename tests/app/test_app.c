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
#include "files_fixture.h"
#include "lnv_test.h"
#include "lunivect/app.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_pro.h"
#include "app_internal.h"
#include "../platform/drop_in.h"
#include "../platform/platform_internal.h"
#include "../ui/ui_date_style.h"
#include "../gpu/test_backend.h"

#if defined(LNV_TEST_APP_SDL3)
#  include <SDL3/SDL.h>
#endif
#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <dxgi.h>
#  include "../gpu/common/dxgi_feedback_win32.h"
#endif

#if defined(__APPLE__)
#  include <TargetConditionals.h>
#endif

#include <float.h>
#include <math.h>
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

static int64_t wd_timeout_ms_(const char *test_name)
{
    const char *v = getenv("LNV_TEST_APP_TIMEOUT_MS");
    const char *drv;
    if (v != NULL && v[0] != '\0') {
        long ms = strtol(v, NULL, 10);
        if (ms >= 1000 && ms <= 600000) return (int64_t)ms;
    }
    /* Shorter default watchdog for destroy_in_callbacks on Wayland (KI-056) to fail fast. */
    drv = getenv("SDL_VIDEO_DRIVER");
    if (drv != NULL && strcmp(drv, "wayland") == 0 &&
        test_name != NULL && strcmp(test_name, "conformance.app.destroy_in_callbacks") == 0) {
        return 10000;
    }
    return 30000; /* 30 s per conformance.app test (instead of silent 300 s CTest hang) */
}

static void wd_dump_wayland_log_tail_(void)
{
    const char *path = getenv("LNV_WAYLAND_DEBUG_LOG");
    const LnvFileSystem *fs = lnv_native_file_system();
    LnvFile *file = NULL;
    uint64_t size = 0u;
    size_t got = 0u;
    char buf[8192];
    if (path == NULL || path[0] == '\0' || fs->open_read(fs->user, path, &file) != LNV_OK) return;
    if (fs->file_size(fs->user, file, &size) == LNV_OK && size != 0u &&
        fs->seek(fs->user, file, size > sizeof(buf) - 1u ? size - (sizeof(buf) - 1u) : 0u) == LNV_OK &&
        fs->read(fs->user, file, buf, sizeof(buf) - 1u, &got) == LNV_OK) {
        buf[got] = '\0';
        fprintf(stderr, "\n--- tail of LNV_WAYLAND_DEBUG_LOG (%s) ---\n%s\n--- end ---\n", path, buf);
    }
    fs->close(fs->user, file);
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
            wd_dump_wayland_log_tail_();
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
    g_wd_.limit_ms = wd_timeout_ms_(test_name);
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

/* For a test of many small steps, which a slow machine needs longer for: the time counts from here again. The limit is
 * for what hangs. */
static void wd_progress_(void)
{
    if (!g_wd_.initialized) return;
    lnv_mutex_lock(&g_wd_.mu);
    g_wd_.deadline_ns = lnv_time_now_ns() + g_wd_.limit_ms * LNV_NS_PER_MS;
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
    LnvGpuBackend backend;
    uint32_t size_mismatches;    /* frames whose target was not width x height */
    void (*frame_hook)(struct WinState *ws, LnvApp *app);   /* optional: runs inside the frame callback */
    void *hook_user;
} WinState;

typedef struct AppFx {
    LnvContext *ctx;
    LnvApp *app;
    uint32_t lost_events, restored_events, close_events, quit_events;
    bool veto_close;
    bool (*event_hook)(void *user, LnvApp *app, const LnvEvent *ev);
    void *event_hook_user;
    LnvLogSink sink;
    uint32_t error_logs;         /* ERROR records so far, wanted or not */
} AppFx;

static bool fx_frame(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    WinState *ws = (WinState *)fr->window_user;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LNV_UNUSED(user);
    memset(&att, 0, sizeof(att));
    att.texture = fr->target;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.store = LNV_GPU_STORE_STORE;
    att.clear[0] = 0.1f;
    att.clear[1] = 0.3f;
    att.clear[2] = 0.6f;
    att.clear[3] = 1.0f;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(fr->cmd, &rp);
    lnv_gpu_cmd_end_render_pass(fr->cmd);
    if (ws == NULL) return false;
    ws->frames++;
    if (fr->live_resize) ws->live_frames++;
    ws->width = fr->width;
    ws->height = fr->height;
    {
        LnvGpuTextureDesc td;
        LnvGpuCaps caps = lnv_gpu_caps_init();
        memset(&td, 0, sizeof(td));
        if (lnv_gpu_device_caps(fr->device, &caps) == LNV_OK) ws->backend = caps.backend;
        if (lnv_gpu_texture_desc(fr->device, fr->target, &td) != LNV_OK || td.width != fr->width || td.height != fr->height) {
            ws->size_mismatches++;
        }
    }
    if (fr->present_time_ns <= 0 || fr->refresh_interval_ns <= 0 || fr->frame_number == 0) ws->bad_timing = true;
    if (ws->destroy_in_frame) {
        ws->destroy_in_frame = false;
        lnv_window_destroy(fr->window);   /* deferred to the end of the iteration */
    }
    if (ws->frame_hook != NULL) ws->frame_hook(ws, app);
    if (ws->animate_left > 0) {
        ws->animate_left--;
        return true;
    }
    return false;
}

static bool fx_event(void *user, LnvApp *app, const LnvEvent *e)
{
    AppFx *f = (AppFx *)user;
    if (f->event_hook != NULL && f->event_hook(f->event_hook_user, app, e)) return true;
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

static void fx_log(void *user, const LnvLogRecord *rec)
{
    AppFx *f = (AppFx *)user;
    if (rec->level >= LNV_LOG_ERROR) f->error_logs++;
    if (rec->level >= lnv_log_default_sink()->min_level) {
        lnv_log_default_sink()->write(lnv_log_default_sink()->user, rec);
    }
}

static LnvGpuBackend g_fx_backend;   /* set by a test that needs one; LNV_GPU_BACKEND_AUTO otherwise */

/* allocator: NULL = default; otherwise borrowed for the context (out-of-memory tests). */
static bool fx_init_alloc(AppFx *f, bool *skipped, const LnvAllocator *allocator)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc d = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvResult r;
    *skipped = false;
    memset(f, 0, sizeof(*f));
    cd.allocator = allocator;
    f->sink = lnv_log_sink_init();
    f->sink.write = fx_log;
    f->sink.user = f;
    f->sink.min_level = LNV_LOG_WARN;
    cd.log = &f->sink;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
#if defined(__APPLE__)
    gd.flags = LNV_GPU_DEVICE_DEBUG;   /* Metal has no software device (RFC-0006) */
#else
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    gd.backend = g_fx_backend;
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

static bool fx_init(AppFx *f, bool *skipped) { return fx_init_alloc(f, skipped, NULL); }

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

/* lnv_app_create retains desc->theme before it allocates the frame statistics; when that allocation
 * fails the reference must be dropped again, or the caller's last release leaves the theme alive. */
static void test_app_create_oom_theme(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTheme *theme = NULL;
    LnvAppDesc d = lnv_app_desc_default();
    LnvApp *app = (LnvApp *)(uintptr_t)1;
    LnvAllocStats st;
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &theme) == LNV_OK);
    d.callbacks.frame = null_frame;
    d.theme = theme;
    /* The LnvApp block itself succeeds; the frame statistics array is the first allocation to fail. */
    lnv_tracking_allocator_fail_after(&tr, 1);
    LNV_CHECK_EQ_INT(lnv_app_create(ctx, &d, &app), LNV_ERR_OUT_OF_MEMORY);
    lnv_tracking_allocator_fail_after(&tr, -1);
    LNV_CHECK(app == NULL);
    lnv_theme_release(theme);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* Whatever fails, and be it the graphics backend after everything else, lnv_app_create gives back all it has taken. Its
 * own allocations come first: the app, its name, and two arrays for the statistics. */
static void test_app_create_fails_with_name(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvAppDesc d = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvAllocStats before, after;
    int64_t n;
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
#if defined(_WIN32)
    gd.backend = LNV_GPU_BACKEND_METAL;
#else
    gd.backend = LNV_GPU_BACKEND_D3D11;
#endif
    d.callbacks.frame = null_frame;
    d.app_name = "Name";
    d.gpu = &gd;
    for (n = -1; n < 40; ++n) { /* -1: only the backend fails */
        LnvApp *app = (LnvApp *)(uintptr_t)1;
        LnvResult r;
        lnv_tracking_allocator_stats(&tr, &before);
        lnv_tracking_allocator_fail_after(&tr, n);
        r = lnv_app_create(ctx, &d, &app);
        lnv_tracking_allocator_fail_after(&tr, -1);
        lnv_tracking_allocator_stats(&tr, &after);
        LNV_CHECK(r != LNV_OK && app == NULL);
        if (n >= 0 && n < 4) LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_EQ_U64(after.live_count, before.live_count);
        LNV_CHECK_EQ_U64(after.live_bytes, before.live_bytes);
        if (after.live_count != before.live_count) printf("  allocation %d\n", (int)n);
    }
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tr);
}

/* What an app takes for the statistics of its frames: ten seconds at 60 Hz, and as much as is asked for. It was 860 KB in
 * every program, which looked like a leak until ten thousand frames had been drawn (KI-2316). */
static void test_app_stats_memory(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvAppDesc d = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvAllocStats before, after;
    LnvApp *app = NULL;
    const size_t a_frame = sizeof(LnvFrameStats) + sizeof(uint64_t);
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
#if defined(_WIN32)
    gd.backend = LNV_GPU_BACKEND_METAL;
#else
    gd.backend = LNV_GPU_BACKEND_D3D11;
#endif
    d.callbacks.frame = null_frame;
    d.gpu = &gd; /* not there: the app gets as far as its own memory, and gives it back */
    lnv_tracking_allocator_stats(&tr, &before);
    LNV_CHECK(lnv_app_create(ctx, &d, &app) != LNV_OK && app == NULL);
    lnv_tracking_allocator_stats(&tr, &after);
    printf("  the most at once: %.1f KB\n", (double)(after.peak_bytes - before.live_bytes) / 1024.0);
    LNV_CHECK(after.peak_bytes >= before.live_bytes + 600u * a_frame);
    LNV_CHECK(after.peak_bytes < before.live_bytes + 600u * a_frame + 65536u);
    d.frame_stats_capacity = 10000u;
    LNV_CHECK(lnv_app_create(ctx, &d, &app) != LNV_OK && app == NULL);
    lnv_tracking_allocator_stats(&tr, &after);
    LNV_CHECK(after.peak_bytes >= before.live_bytes + 10000u * a_frame);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tr);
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
    int cycle;
    memset(&b, 0, sizeof(b));
    wd_begin_("conformance.app.destroy_in_callbacks");
    FX_INIT(&f);
    wd_step_("mk_window wb");
    wb = mk_window(&f, &b, LNV_FRAME_CONTINUOUS, 120, 90, 0);
    LNV_REQUIRE(wb != NULL);
    /* Repeat 8 consecutive cycles of mid-frame window destruction while wb runs continuously
     * to reliably exercise the Wayland FIFO WSI teardown race (KI-056). */
    for (cycle = 0; cycle < 8; ++cycle) {
        uint32_t af, bf;
        memset(&a, 0, sizeof(a));
        wd_step_("mk_window wa");
        wa = mk_window(&f, &a, LNV_FRAME_CONTINUOUS, 120, 90, 0);
        LNV_REQUIRE(wa != NULL);
        ida = lnv_window_id(wa);
        wd_step_("poll_n(2)");
        poll_n(&f, 2);
        a.destroy_in_frame = true;
        wd_step_("poll_n(1) destroy wa in frame");
        poll_n(&f, 1);
        LNV_CHECK(lnv_window_from_id(f.app, ida) == NULL);
        af = a.frames;
        bf = b.frames;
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
    /* No present callback registered: RFC-0033 §5 guarantees zero extra feedback wake-ups. */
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
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(lnv_app_device(f.app), &caps));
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
    if ((caps.features & LNV_GPU_FEAT_FRAME_TIMING) != 0u) {
        /* Completed frames (all except at most frames_in_flight recent frames) carry gpu_time_ns >= 0. */
        printf("  frame_stats: %u/%u measured (oldest gpu_time_ns=%lld)\n", (unsigned)measured, (unsigned)n,
               (long long)st[0].gpu_time_ns);
        LNV_CHECK(measured >= n - LNV_GPU_MAX_FRAMES_IN_FLIGHT);
    } else {
        LNV_CHECK_EQ_U64(measured, 0);
    }
    LNV_CHECK_EQ_U64(st[n - 1].frame_number, s.frames);   /* ends with the newest */
    LNV_CHECK_OK(lnv_app_write_frame_stats_csv(f.app, csv));
    LNV_CHECK_EQ_INT(count_lines(csv), (int)s.frames + 1);   /* header + every frame: fewer than are kept */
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
    {   /* [KI-2050] longer than the 260 characters that Windows takes without help */
        FilesFolder folder;
        char path[900], first[8];
        LNV_REQUIRE(files_folder_begin(&folder, "stats"));
        LNV_REQUIRE(files_make_long(folder.path, 335u, path, sizeof(path) - 20u));
        (void)snprintf(path + strlen(path), 20u, "/stats.csv");
        LNV_CHECK_OK(lnv_app_write_frame_stats_csv(f.app, path));
        LNV_CHECK(files_read(path, first, sizeof(first)) > 100 && memcmp(first, "window_i", 8u) == 0);
        files_folder_end(&folder);
    }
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
#  if defined(_WIN32)
    {   /* RFC-0003 Rev 2: WM_SIZING presents a frame of the size the window is about to take */
        LnvNativeSurface surf;
        RECT wr, cr, now;
        BOOL full_windows = TRUE;
        bool ahead = s.backend == LNV_GPU_BACKEND_D3D11 || s.backend == LNV_GPU_BACKEND_D3D12;
        wd_step_("WM_SIZING");
        if (SystemParametersInfoW(SPI_GETDRAGFULLWINDOWS, 0, &full_windows, 0) && !full_windows) ahead = false;
        LNV_REQUIRE(lnv_platform_window_native_surface(lnv_window_platform(w), &surf) == LNV_OK);
        LNV_REQUIRE(GetWindowRect((HWND)surf.window, &wr) && GetClientRect((HWND)surf.window, &cr));
        wr.right += 50;
        wr.bottom += 30;
        (void)SendMessageW((HWND)surf.window, WM_SIZING, WMSZ_BOTTOMRIGHT, (LPARAM)&wr);
        if (ahead) {
            LNV_CHECK_EQ_U64(s.live_frames, 2);
            LNV_CHECK_EQ_INT((int32_t)s.width, cr.right + 50);
            LNV_CHECK_EQ_INT((int32_t)s.height, cr.bottom + 30);
        } else {   /* the swapchain follows the window, or the system drags outlines only */
            LNV_CHECK_EQ_U64(s.live_frames, 1);
        }
        LNV_CHECK_EQ_U64(s.size_mismatches, 0);
        LNV_CHECK(GetClientRect((HWND)surf.window, &now) && now.right == cr.right && now.bottom == cr.bottom);
    }
#  endif
    wd_step_("destroy w & fx_destroy");
    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}

/* A Vulkan swapchain on Windows follows the window, so App must not draw ahead of a border there: the
 * frame would claim a size its target does not have. */
static void test_live_resize_vulkan(void)
{
#  if defined(_WIN32)
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    bool usable;
    gd.backend = LNV_GPU_BACKEND_VULKAN;
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    usable = lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK;
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
    if (!usable) {
        printf("  skip (T5-PLAT-04): no software Vulkan device here (CI installs lavapipe)\n");
        return;
    }
    g_fx_backend = LNV_GPU_BACKEND_VULKAN;
    test_live_resize();
    g_fx_backend = LNV_GPU_BACKEND_AUTO;
#  else
    printf("  skip (T5-PLAT-04): WM_SIZING exists on Windows only\n");
#  endif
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
            NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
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

/* Starts an app whose context allocates from `tr`; on failure frees what it made and returns false. */
static bool fx_init_tracked_(AppFx *f, LnvTrackingAllocator *tr, const char *test_name)
{
    bool skipped = false;
    wd_begin_(test_name);
    if (lnv_tracking_allocator_init(tr, NULL) != LNV_OK) {
        wd_end_();
        lnv_test_failf(__FILE__, __LINE__, "tracking allocator init failed");
        return false;
    }
    wd_step_("fx_init");
    if (!fx_init_alloc(f, &skipped, &tr->iface)) {
        wd_end_();
        if (!skipped) lnv_test_failf(__FILE__, __LINE__, "no app (see above)");
        if (!skipped && f->ctx != NULL) lnv_context_destroy(f->ctx);
        lnv_tracking_allocator_destroy(tr);
        return false;
    }
    wd_set_app_(f->app);
    return true;
}

static void fx_destroy_tracked_(AppFx *f, LnvTrackingAllocator *tr)
{
    LnvAllocStats st;
    fx_destroy(f);
    wd_end_();
    lnv_tracking_allocator_stats(tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(tr);
}

static LnvWindow *mk_ui_window_(AppFx *f, WinState *ws, LnvFrameMode mode);

/* A value that never gets its memory. */
typedef struct OomModel_ {
    LnvModel base;
    bool fails;
    LnvModelChangedFn changed;
    void *changed_user;
} OomModel_;

static LnvResult oom_model_get_(LnvModel *m, const char *path, LnvValue *out)
{
    LNV_UNUSED(path);
    if (((const OomModel_ *)m)->fails) return LNV_ERR_OUT_OF_MEMORY;
    *out = lnv_value_string("back", 4u);
    return LNV_OK;
}

static LnvResult oom_model_set_(LnvModel *m, const char *path, const LnvValue *value)
{
    LNV_UNUSED(m);
    LNV_UNUSED(path);
    LNV_UNUSED(value);
    return LNV_ERR_UNSUPPORTED;
}

static LnvResult oom_model_subscribe_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(path);
    ((OomModel_ *)m)->changed = fn;
    ((OomModel_ *)m)->changed_user = user;
    *out_token = 1u;
    return LNV_OK;
}

static void oom_model_unsubscribe_(LnvModel *m, uint64_t token)
{
    LNV_UNUSED(token);
    ((OomModel_ *)m)->changed = NULL;
}

/* KI-398: one text without memory stopped the whole window. What there is is drawn, and the update is tried again later. */
static void test_update_oom_still_draws(void)
{
    static const LnvModelVtbl vtbl = {(uint32_t)sizeof(LnvModelVtbl), oom_model_get_, oom_model_set_, oom_model_subscribe_,
                                      oom_model_unsubscribe_};
    LnvTrackingAllocator tr;
    AppFx f;
    WinState s;
    LnvWindow *w;
    LnvUi *ui;
    LnvNode text = {0u};
    LnvBindingDesc b;
    OomModel_ m;
    int64_t until;
    uint32_t before;
    if (!fx_init_tracked_(&f, &tr, "conformance.app.update_oom_still_draws")) return;
    memset(&s, 0, sizeof(s));
    memset(&m, 0, sizeof(m));
    m.base.vtbl = &vtbl;
    w = mk_ui_window_(&f, &s, LNV_FRAME_ON_DEMAND);
    LNV_REQUIRE(w != NULL);
    ui = lnv_window_ui(w);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &text) == LNV_OK && lnv_node_append(ui, lnv_ui_root(ui), text) == LNV_OK);
    b = lnv_binding_desc_default();
    b.model = &m.base;
    b.path = "k";
    b.mode = LNV_BINDING_ONE_WAY;
    LNV_REQUIRE(lnv_node_bind(ui, text, LNV_PROP_TEXT, &b, NULL) == LNV_OK);
    wd_step_("settle");
    settle(&f, &s);
    LNV_CHECK(s.frames > 0u && strcmp(lnv_node_get_string(ui, text, LNV_PROP_TEXT, NULL), "back") == 0);

    /* It fails: a frame at once all the same, and one for each new attempt, not one after the other. */
    wd_step_("fails");
    m.fails = true;
    before = s.frames;
    LNV_REQUIRE(m.changed != NULL);
    m.changed(m.changed_user, "k");
    until = lnv_time_now_ns() + 900 * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < until) {
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }
    printf("  %u frames in 900 ms of failures\n", (unsigned)(s.frames - before));
    LNV_CHECK(s.frames - before >= 2u && s.frames - before <= 5u);

    /* A frame that somebody asks for does not wait for the next attempt either. */
    wd_step_("asked for");
    before = s.frames;
    lnv_window_request_frame(w);
    poll_n(&f, 2);
    LNV_CHECK(s.frames > before);

    wd_step_("recovers");
    m.fails = false;
    until = lnv_time_now_ns() + 3000 * LNV_NS_PER_MS;
    while (lnv_ui_needs_frame(ui, NULL) && lnv_time_now_ns() < until) {
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }
    settle(&f, &s);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));
    before = s.frames;
    poll_n(&f, 5);
    LNV_CHECK_EQ_INT(s.frames, before);
    wd_step_("fx_destroy");
    lnv_window_destroy(w);
    fx_destroy_tracked_(&f, &tr);
}

/* lnv_app_set_theme(NULL) that fails must leave the app as it was: still holding the user theme. */
static void test_set_theme_oom(void)
{
    LnvTrackingAllocator tr;
    AppFx f;
    LnvTheme *theme = NULL;
    LnvAllocStats before, after;
    if (!fx_init_tracked_(&f, &tr, "conformance.app.set_theme_oom")) return;
    wd_step_("set_theme");
    LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_DARK, NULL, &theme) == LNV_OK);
    LNV_CHECK_OK(lnv_app_set_theme(f.app, theme));
    lnv_theme_release(theme); /* the app holds the only reference now */
    lnv_tracking_allocator_stats(&tr, &before);
    lnv_tracking_allocator_fail_after(&tr, 0);
    LNV_CHECK_EQ_INT(lnv_app_set_theme(f.app, NULL), LNV_ERR_OUT_OF_MEMORY);
    lnv_tracking_allocator_fail_after(&tr, -1);
    lnv_tracking_allocator_stats(&tr, &after);
    LNV_CHECK_EQ_U64(after.live_count, before.live_count);
    LNV_CHECK_OK(lnv_app_set_theme(f.app, NULL));
    wd_step_("fx_destroy");
    fx_destroy_tracked_(&f, &tr);
}

static LnvResult create_window_failing_after_(LnvApp *app, LnvTrackingAllocator *tr, bool ui, int64_t n,
                                              LnvWindow **out)
{
    LnvWindowDesc d = lnv_window_desc_default();
    LnvResult r;
    d.title = "Lunivect OOM window";
    d.width = 160;
    d.height = 120;
    d.frame_mode = LNV_FRAME_ON_DEMAND;
    d.ui = ui;
    lnv_tracking_allocator_fail_after(tr, n);
    r = lnv_window_create(app, &d, out);
    lnv_tracking_allocator_fail_after(tr, -1);
    return r;
}

static LnvWindow *mk_ui_window_(AppFx *f, WinState *ws, LnvFrameMode mode)
{
    LnvWindowDesc d = lnv_window_desc_default();
    LnvWindow *win = NULL;
    d.title = "Lunivect app test";
    d.width = 200;
    d.height = 150;
    d.frame_mode = mode;
    d.user = ws;
    d.ui = true;
    if (lnv_window_create(f->app, &d, &win) != LNV_OK) printf("  window: %s\n", lnv_context_last_error(f->ctx));
    return win;
}

#if defined(LNV_TEST_APP_SDL3)
/* How dates are written follows the system in every window (RFC-0041 §5). What the system says is not known here, so each
 * window first gets a style of its own, which must be gone afterwards. */
static bool date_style_set_own_(LnvWindow *w)
{
    LnvDateStyle own = *lnv_date_style_default();
    own.date = "'own' yyyy.M.d";
    return lnv_ui_set_date_style(lnv_window_ui(w), &own) == LNV_OK;
}

static bool date_style_is_own_(const LnvWindow *w)
{
    return strcmp(lnv_ui_date_style_(lnv_window_ui(w))->date, "'own' yyyy.M.d") == 0;
}

static void test_date_language(void)
{
    AppFx f;
    WinState s;
    LnvWindow *w[4];
    LnvEvent ev;
    LnvTrackingAllocator tr;
    int64_t n;
    bool done = false, skipped = false;
    memset(&s, 0, sizeof(s));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_LOCALE_CHANGED;
    wd_begin_("conformance.app.date_language");
    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    if (!fx_init_alloc(&f, &skipped, &tr.iface)) {
        LNV_CHECK(skipped);
        lnv_tracking_allocator_destroy(&tr);
        wd_end_();
        return;
    }
    wd_set_app_(f.app);
    w[0] = mk_ui_window_(&f, &s, LNV_FRAME_ON_DEMAND);
    w[1] = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 200, 150, LNV_PLATFORM_WINDOW_RESIZABLE); /* has no UI */
    w[2] = mk_ui_window_(&f, &s, LNV_FRAME_ON_DEMAND);
    LNV_REQUIRE(w[0] != NULL && w[1] != NULL && w[2] != NULL);
    LNV_REQUIRE(date_style_set_own_(w[0]) && date_style_set_own_(w[2]));

    /* Nothing happens before the call, and nothing changes if it fails. */
    lnv_app_dispatch_event_for_test_(f.app, &ev);
    LNV_CHECK(date_style_is_own_(w[0]) && date_style_is_own_(w[2]));
    LNV_CHECK_EQ_INT(lnv_app_set_date_language(NULL, "de"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_app_set_date_language(f.app, "not a language"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_app_set_date_language(f.app, ""), LNV_ERR_INVALID_ARGUMENT);
    lnv_app_dispatch_event_for_test_(f.app, &ev);
    LNV_CHECK(date_style_is_own_(w[0]) && date_style_is_own_(w[2]));
    for (n = 0; n < 64 && !done; ++n) {   /* out of memory: both windows or none */
        LnvResult r;
        lnv_tracking_allocator_fail_after(&tr, n);
        r = lnv_app_set_date_language(f.app, "de-DE");
        lnv_tracking_allocator_fail_after(&tr, -1);
        done = r != LNV_ERR_OUT_OF_MEMORY;
        LNV_CHECK(date_style_is_own_(w[0]) == !done && date_style_is_own_(w[2]) == !done);
        if (!done) lnv_app_dispatch_event_for_test_(f.app, &ev);
        LNV_CHECK(date_style_is_own_(w[0]) == !done);
        if (done) LNV_CHECK_OK(r);
    }
    LNV_CHECK(done && n > 2);

    /* A later window has it from the start; when the system changes, all of them follow. */
    w[3] = mk_ui_window_(&f, &s, LNV_FRAME_ON_DEMAND);
    LNV_REQUIRE(w[3] != NULL);
    LNV_CHECK(lnv_window_ui(w[3])->date_style != NULL);
    LNV_CHECK(strcmp(lnv_ui_date_style_(lnv_window_ui(w[3]))->months[2], lnv_ui_date_style_(lnv_window_ui(w[0]))->months[2]) == 0);
    LNV_REQUIRE(date_style_set_own_(w[0]) && date_style_set_own_(w[2]) && date_style_set_own_(w[3]));
    lnv_app_dispatch_event_for_test_(f.app, &ev);
    LNV_CHECK(!date_style_is_own_(w[0]) && !date_style_is_own_(w[2]) && !date_style_is_own_(w[3]));

    /* Without memory they keep what they have; the next change is another chance. */
    LNV_REQUIRE(date_style_set_own_(w[0]) && date_style_set_own_(w[2]) && date_style_set_own_(w[3]));
    lnv_tracking_allocator_fail_after(&tr, 0);
    lnv_app_dispatch_event_for_test_(f.app, &ev);
    lnv_tracking_allocator_fail_after(&tr, -1);
    LNV_CHECK(date_style_is_own_(w[0]) && date_style_is_own_(w[2]) && date_style_is_own_(w[3]));
    LNV_CHECK_OK(lnv_app_set_date_language(f.app, NULL));   /* the settings of the user */
    LNV_CHECK(!date_style_is_own_(w[0]) && !date_style_is_own_(w[2]) && !date_style_is_own_(w[3]));

    lnv_window_destroy(w[3]);
    lnv_window_destroy(w[2]);
    lnv_window_destroy(w[1]);
    lnv_window_destroy(w[0]);
    fx_destroy(&f);
    {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&tr, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
        lnv_tracking_allocator_destroy(&tr);
    }
    wd_end_();
}

/* KI-1262: lnv_app_destroy must release app->date_language when not cleared to NULL beforehand. */
static void test_date_language_destroy_no_leak(void)
{
    AppFx f;
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    bool skipped = false;
    wd_begin_("conformance.app.date_language_destroy_no_leak");
    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    if (!fx_init_alloc(&f, &skipped, &tr.iface)) {
        LNV_CHECK(skipped);
        lnv_tracking_allocator_destroy(&tr);
        wd_end_();
        return;
    }
    wd_set_app_(f.app);
    LNV_CHECK_OK(lnv_app_set_date_language(f.app, "de-DE"));
    fx_destroy(&f);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
    wd_end_();
}

static LnvColor8 platform_bg_(const LnvWindow *w)
{
    return lnv_window_platform(w)->background;
}

static LnvColor8 theme_bg_(LnvTheme *t)
{
    LnvValue v;
    if (lnv_theme_token(t, "window.background", &v) == LNV_OK && v.type == LNV_VALUE_COLOR) return v.u.color;
    lnv_test_failf(__FILE__, __LINE__, "theme has no window.background colour");
    return lnv_color8(0u, 0u, 0u, 0u);
}

/* RFC-0003 Rev 2: a UI window's undrawn areas have the theme's colour, from creation on and after a
 * theme change; the colour of a window the application draws itself is unknown, so none is set. Where
 * the platform has no such colour (KI-301), App does not try, and theme changes log no errors. */
static void test_window_background(void)
{
    AppFx f;
    WinState s;
    LnvTheme *dark = NULL, *light = NULL;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvWindow *w, *own;
    LnvColor8 bg, want;
    uint32_t errors;
    memset(&s, 0, sizeof(s));
    wd_begin_("conformance.app.window_background");
    FX_INIT(&f);
    LNV_CHECK_OK(lnv_platform_caps_ex(lnv_app_platform(f.app), &cx));
#if defined(_WIN32)
    LNV_CHECK(cx.window_background);
#elif defined(__linux__) && !defined(__ANDROID__)
    {
        LnvPlatformCaps pc;
        lnv_platform_caps(lnv_app_platform(f.app), &pc);
        if (strcmp(pc.video_driver, "x11") == 0) LNV_CHECK(cx.window_background);
        else LNV_CHECK(!cx.window_background);
    }
#endif
    LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_DARK, NULL, &dark) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &light) == LNV_OK);
    LNV_CHECK_OK(lnv_app_set_theme(f.app, dark));
    errors = f.error_logs;
    w = mk_ui_window_(&f, &s, LNV_FRAME_ON_DEMAND);
    LNV_REQUIRE(w != NULL);
    bg = platform_bg_(w);
    want = theme_bg_(dark);
    LNV_CHECK(bg.r == want.r && bg.g == want.g && bg.b == want.b && bg.a == 255u);
    LNV_CHECK_OK(lnv_app_set_theme(f.app, light));
    settle_app_frames(&f);
    if (cx.window_background) {
        bg = platform_bg_(w);
        want = theme_bg_(light);
        LNV_CHECK(bg.r == want.r && bg.g == want.g && bg.b == want.b && bg.a == 255u);
    }
    LNV_CHECK_EQ_U64(f.error_logs, errors);
    own = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 200, 150, LNV_PLATFORM_WINDOW_RESIZABLE);
    LNV_REQUIRE(own != NULL);
    settle_app_frames(&f);
    LNV_CHECK_EQ_INT(platform_bg_(own).a, 0);
    lnv_window_destroy(own);
    lnv_window_destroy(w);
    lnv_theme_release(light);
    lnv_theme_release(dark);
    fx_destroy(&f);
    wd_end_();
}

static void drag_finish_count_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_CHECK(((const LnvDragFinishEventArgs *)ev->args)->cancelled);
    ++*(uint32_t *)user;
}

/* Drag and drop is on in the windows there are and in those that come later (RFC-0040 §2.4); a window that is destroyed
 * during a drag ends it. */
static bool drag_out_event_(void *user, LnvApp *app, const LnvEvent *ev)
{
    LNV_UNUSED(app);
    if (ev->type == LNV_EVENT_DRAG_OUT_COMPLETE && ev->u.drag_out.drag_id == 5u) ++*(uint32_t *)user;
    return false;
}

static void test_enable_drag_drop(void)
{
    AppFx f;
    WinState s;
    LnvWindow *w[3];
    LnvUiDragDesc dd = lnv_ui_drag_desc_default();
    LnvEvent ev;
    LnvNode card;
    LnvUi *ui;
    uint32_t i, finished = 0u, outs = 0u;
    memset(&s, 0, sizeof(s));
    wd_begin_("conformance.app.enable_drag_drop");
    FX_INIT(&f);
    f.event_hook = drag_out_event_;
    f.event_hook_user = &outs;
    w[0] = mk_ui_window_(&f, &s, LNV_FRAME_ON_DEMAND);
    w[1] = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 200, 150, LNV_PLATFORM_WINDOW_RESIZABLE); /* has no UI */
    LNV_REQUIRE(w[0] != NULL && w[1] != NULL);
    LNV_CHECK_EQ_INT(lnv_app_enable_drag_drop(NULL, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_app_enable_drag_drop(f.app, 2u), LNV_ERR_INVALID_ARGUMENT);
    /* What the program has dragged out itself is its own affair, with and without that. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_DRAG_OUT_COMPLETE;
    ev.u.drag_out.drag_id = 5u;
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &ev));
    settle_app_frames(&f);
    LNV_CHECK_EQ_U64(outs, 1u);
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(lnv_window_ui(w[0]), NULL)); /* by the program itself: no reason to complain */
    LNV_CHECK_OK(lnv_app_enable_drag_drop(f.app, 0u));
    w[2] = mk_ui_window_(&f, &s, LNV_FRAME_ON_DEMAND);
    LNV_REQUIRE(w[2] != NULL);
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &ev));
    settle_app_frames(&f);
    LNV_CHECK_EQ_U64(outs, 2u);
    LNV_CHECK_OK(lnv_app_enable_drag_drop(f.app, LNV_APP_DRAG_DROP_OLD_EVENTS));
    for (i = 0u; i < 3u; i += 2u) {
        LNV_CHECK_EQ_INT(lnv_ui_enable_drag_drop(lnv_window_ui(w[i]), NULL), LNV_ERR_ALREADY_EXISTS);
    }
    settle_app_frames(&f);
    ui = lnv_window_ui(w[2]);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &card) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), card));
    LNV_CHECK_OK(lnv_node_on(ui, card, LNV_UI_EVENT_DRAG_FINISH, 0u, drag_finish_count_, &finished, NULL));
    settle_app_frames(&f);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = lnv_time_now_ns();
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = 5.0f;
    ev.u.pointer.y = 5.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    settle_app_frames(&f);
    LNV_CHECK_OK(lnv_ui_start_drag(ui, card, &dd));
    settle_app_frames(&f);
    LNV_CHECK_EQ_U64(finished, 0u);
    lnv_window_destroy(w[2]);
    LNV_CHECK_EQ_U64(finished, 1u);
    settle_app_frames(&f);
    lnv_window_destroy(w[1]);
    lnv_window_destroy(w[0]);
    fx_destroy(&f);
    wd_end_();
}
#endif

#if defined(LNV_TEST_APP_SDL3)
/* ==== Drags of other programs (RFC-0040 §6.1) ================================================= */

typedef struct DropSpy_ {
    char log[1024];
    LnvWindow *close;                    /* this one, in onDrop */
} DropSpy_;

static void drop_note_(DropSpy_ *s, const char *what, const char *text)
{
    const size_t at = strlen(s->log);
    (void)snprintf(s->log + at, sizeof(s->log) - at, "%s%s;", what, text != NULL ? text : "");
}

static bool drop_old_event_(void *user, LnvApp *app, const LnvEvent *ev)
{
    DropSpy_ *s = (DropSpy_ *)user;
    char text[96];
    LNV_UNUSED(app);
    switch (ev->type) {
    case LNV_EVENT_DROP_BEGIN: drop_note_(s, "begin", NULL); break;
    case LNV_EVENT_DROP_POSITION:
        (void)snprintf(text, sizeof(text), " %d,%d", (int)ev->u.drop.x, (int)ev->u.drop.y);
        drop_note_(s, "at", text);
        break;
    case LNV_EVENT_DROP_FILE: drop_note_(s, "file ", ev->u.drop.text); break;
    case LNV_EVENT_DROP_TEXT: drop_note_(s, "text ", ev->u.drop.text); break;
    case LNV_EVENT_DROP_COMPLETE: drop_note_(s, "end", NULL); break;
    default: return false;
    }
    return true;
}

static void drop_taken_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DropSpy_ *s = (DropSpy_ *)user;
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
    char text[96];
    LNV_UNUSED(ui);
    LNV_CHECK(a->external && a->local == NULL);
    (void)snprintf(text, sizeof(text), " %s:%.*s", a->type, (int)a->data_size, a->data != NULL ? (const char *)a->data : "");
    drop_note_(s, "control", text);
    if (s->close != NULL) lnv_window_destroy(s->close);
}

static LnvDropInput drop_input_(const LnvWindow *w, LnvDropPhase phase, const char *const *types, uint32_t n, float x)
{
    LnvDropInput in = lnv_drop_input_default();
    in.phase = phase;
    in.window_id = lnv_window_id(w);
    in.position = lnv_vec2(x, 7.0f);
    in.types = types;
    in.type_count = n;
    return in;
}

/* A whole drag to one place: the actions of OVER and of DROP, as "2/1" would be, and in `s->log` who was told what. */
static bool drop_there_(AppFx *f, DropSpy_ *s, const LnvWindow *w, const char *const *types, uint32_t n, float x, const char *data,
                        const char *const *files, uint32_t file_count, LnvDragAction over, LnvDragAction done, const char *expected)
{
    LnvDropInput in = drop_input_(w, LNV_DROP_PHASE_OVER, types, n, x);
    LnvDropReply reply;
    LnvDragAction first;
    s->log[0] = '\0';
    lnv_app_drop_for_test_(f->app, &in, &reply);
    first = reply.action;
    in.phase = LNV_DROP_PHASE_DROP;
    in.type = types[reply.type];
    in.data = (const uint8_t *)data;
    in.data_size = strlen(data);
    in.files = files;
    in.file_count = file_count;
    lnv_app_drop_for_test_(f->app, &in, &reply);
    settle_app_frames(f);
    if (first != over || reply.action != done || strcmp(s->log, expected) != 0) {
        printf("  over %u, done %u, log '%s'\n", (unsigned)first, (unsigned)reply.action, s->log);
        return false;
    }
    return true;
}

static void test_drop_from_other_programs(void)
{
    static const char *const words[2] = { "image/png", "text/plain" };
    static const char *const both[3] = { "text/plain", "x/other", "text/uri-list" };
    static const char *const files[2] = { "/a b", "/c" };
    AppFx f;
    WinState s;
    DropSpy_ spy;
    LnvWindow *w[2];
    LnvNode card;
    LnvUi *ui;
    LnvDropInput in;
    LnvDropReply reply;
    memset(&s, 0, sizeof(s));
    memset(&spy, 0, sizeof(spy));
    wd_begin_("conformance.app.drop_from_other_programs");
    FX_INIT(&f);
    f.event_hook = drop_old_event_;
    f.event_hook_user = &spy;
    w[0] = mk_ui_window_(&f, &s, LNV_FRAME_ON_DEMAND);
    w[1] = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 200, 150, LNV_PLATFORM_WINDOW_RESIZABLE); /* has no UI */
    LNV_REQUIRE(w[0] != NULL && w[1] != NULL);
    LNV_CHECK_OK(lnv_app_enable_drag_drop(f.app, 0u));
#if defined(_WIN32)
    LNV_CHECK(lnv_win32_drop_target_for_test_(lnv_window_platform(w[0])) != NULL);
    LNV_CHECK(lnv_win32_drop_target_for_test_(lnv_window_platform(w[1])) != NULL);
#endif
    ui = lnv_window_ui(w[0]);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &card) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, card, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_string(ui, card, LNV_PROP_DROP_TYPES, "text/plain"));
    LNV_CHECK_OK(lnv_node_on(ui, card, LNV_UI_EVENT_DROP, 0u, drop_taken_, &spy, NULL));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), card));
    settle_app_frames(&f);

    /* Only controls get something, and only what they want. */
    LNV_CHECK(drop_there_(&f, &spy, w[0], words, 2u, 5.0f, "hi", NULL, 0u, LNV_DRAG_ACTION_COPY, LNV_DRAG_ACTION_COPY, "control text/plain:hi;"));
    LNV_CHECK(drop_there_(&f, &spy, w[0], words, 1u, 5.0f, "hi", NULL, 0u, 0u, 0u, ""));
    LNV_CHECK(drop_there_(&f, &spy, w[0], words, 2u, 90.0f, "hi", NULL, 0u, 0u, 0u, ""));
    LNV_CHECK(drop_there_(&f, &spy, w[1], both, 3u, 5.0f, "hi", files, 2u, 0u, 0u, ""));

    /* With the events of before, for the rest. */
    LNV_CHECK_OK(lnv_app_enable_drag_drop(f.app, LNV_APP_DRAG_DROP_OLD_EVENTS));
    LNV_CHECK(drop_there_(&f, &spy, w[0], words, 2u, 5.0f, "hi", NULL, 0u, LNV_DRAG_ACTION_COPY, LNV_DRAG_ACTION_COPY, "control text/plain:hi;"));
    LNV_CHECK(drop_there_(&f, &spy, w[0], words, 2u, 90.0f, "one\r\n\r\ntwo\nthree", NULL, 0u, LNV_DRAG_ACTION_COPY, LNV_DRAG_ACTION_COPY,
                          "begin;at 90,7;text one;text two;text three;end;"));
    LNV_CHECK(drop_there_(&f, &spy, w[1], both, 3u, 5.0f, "file:///a%20b\r\n", files, 2u, LNV_DRAG_ACTION_COPY, LNV_DRAG_ACTION_COPY,
                          "begin;at 5,7;file /a b;file /c;end;"));
    LNV_CHECK(drop_there_(&f, &spy, w[1], words, 1u, 5.0f, "png", NULL, 0u, 0u, 0u, ""));   /* there is no event for that */

    /* Not without permission, not after an error, and not when the pointer has left the window. */
    spy.log[0] = '\0';
    in = drop_input_(w[1], LNV_DROP_PHASE_OVER, both, 3u, 5.0f);
    in.allowed = LNV_DRAG_ACTION_LINK | LNV_DRAG_ACTION_MOVE;
    lnv_app_drop_for_test_(f.app, &in, &reply);
    LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_NONE);
    in.allowed = LNV_DRAG_ACTION_COPY;
    lnv_app_drop_for_test_(f.app, &in, &reply);
    LNV_CHECK(reply.action == LNV_DRAG_ACTION_COPY && reply.type == 2u);
    in.phase = LNV_DROP_PHASE_DROP;
    in.type = both[2];
    in.result = LNV_ERR_IO;
    lnv_app_drop_for_test_(f.app, &in, &reply);
    LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_NONE);
    in.phase = LNV_DROP_PHASE_OVER;
    lnv_app_drop_for_test_(f.app, &in, &reply);
    in.phase = LNV_DROP_PHASE_LEAVE;
    lnv_app_drop_for_test_(f.app, &in, &reply);
    in.phase = LNV_DROP_PHASE_DROP;
    in.result = LNV_OK;
    lnv_app_drop_for_test_(f.app, &in, &reply);
    LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_NONE);
    in.phase = LNV_DROP_PHASE_OVER;
    in.window_id = 0xFFFFFFu;
    lnv_app_drop_for_test_(f.app, &in, &reply);
    LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_NONE);
    settle_app_frames(&f);
    LNV_CHECK(spy.log[0] == '\0');

    /* A handler closes the window. */
    spy.close = w[0];
    LNV_CHECK(drop_there_(&f, &spy, w[0], words, 2u, 5.0f, "last", NULL, 0u, LNV_DRAG_ACTION_COPY, LNV_DRAG_ACTION_COPY, "control text/plain:last;"));
    LNV_CHECK(lnv_window_from_id(f.app, (uint32_t)in.window_id) == NULL);
    /* LnvDataOffer.provide and .release and LnvClipboardReadFn run in the platform, of which the application does not know. */
    lnv_platform_call_out_(lnv_app_platform(f.app), true);
    lnv_app_destroy(f.app);
    lnv_platform_call_back_(lnv_app_platform(f.app), true);
    LNV_CHECK(lnv_window_from_id(f.app, lnv_window_id(w[1])) == w[1]);
    lnv_window_destroy(w[1]);
    fx_destroy(&f);
    wd_end_();
}
#endif

/* Allocations made by one successful lnv_window_create, or 0 when it fails. */
static int64_t count_window_allocations_(AppFx *f, LnvTrackingAllocator *tr, bool ui)
{
    LnvAllocStats a, b;
    LnvWindow *w = NULL;
    lnv_tracking_allocator_stats(tr, &a);
    if (create_window_failing_after_(f->app, tr, ui, -1, &w) != LNV_OK) return 0;
    lnv_tracking_allocator_stats(tr, &b);
    lnv_window_destroy(w);
    return (int64_t)(b.total_count - a.total_count);
}

#define CREATE_SWEEP_MAX_ 512

typedef struct CreateSweep_ {
    LnvTrackingAllocator *tr;
    int64_t fail_after[CREATE_SWEEP_MAX_];
    uint32_t count, next;
    uint32_t failures, wrong_results;
} CreateSweep_;

/* Sweep every allocation point of lnv_window_create including all allocations inside lnv_ui_create
 * (KI-081 was fixed in PR #234). */
static void create_sweep_plan_(CreateSweep_ *s, int64_t plain, int64_t full)
{
    int64_t n;
    (void)plain;
    s->count = 0u;
    s->next = 0u;
    for (n = 0; n < full && s->count < CREATE_SWEEP_MAX_; ++n) {
        s->fail_after[s->count++] = n;
    }
}

static void create_sweep_step_(WinState *ws, LnvApp *app)
{
    CreateSweep_ *s = (CreateSweep_ *)ws->hook_user;
    LnvWindow *w = (LnvWindow *)(uintptr_t)1;
    LnvResult r;
    if (s->next >= s->count) return;
    wd_progress_(); /* 472 windows in all: 10 s, and on a busy machine of the CI more than 30 s */
    r = create_window_failing_after_(app, s->tr, true, s->fail_after[s->next++], &w);
    if (r == LNV_OK) {
        lnv_window_destroy(w); /* the measured count was off by a few allocations */
        return;
    }
    s->failures++;
    if (r != LNV_ERR_OUT_OF_MEMORY || w != NULL) s->wrong_results++;
}

/* Out-of-memory failures inside lnv_window_create unwind cleanly while another window keeps
 * presenting, both outside callbacks and inside a frame callback (GPU frame open). */
static void test_window_create_oom(void)
{
    LnvTrackingAllocator tr;
    AppFx f;
    WinState ws;
    CreateSweep_ sw;
    LnvWindow *a;
    int64_t plain, full;
    int i;
    memset(&ws, 0, sizeof(ws));
    memset(&sw, 0, sizeof(sw));
    if (!fx_init_tracked_(&f, &tr, "conformance.app.window_create_oom")) return;
    wd_step_("first window");
    a = mk_ui_window_(&f, &ws, LNV_FRAME_CONTINUOUS);
    LNV_REQUIRE(a != NULL);
    poll_n(&f, 3);
    plain = count_window_allocations_(&f, &tr, false);
    full = count_window_allocations_(&f, &tr, true);
    LNV_REQUIRE(plain > 0 && full > plain);
    printf("  window_create_oom: %lld allocations without UI, %lld with UI\n", (long long)plain, (long long)full);
    sw.tr = &tr;
    ws.hook_user = &sw;

    wd_step_("sweep outside callbacks");
    create_sweep_plan_(&sw, plain, full);
    while (sw.next < sw.count) {
        create_sweep_step_(&ws, f.app);
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    }
    LNV_CHECK(sw.failures >= (uint32_t)plain);
    LNV_CHECK_EQ_INT((int)sw.wrong_results, 0);

    wd_step_("sweep inside frame callbacks");
    sw.failures = 0u;
    create_sweep_plan_(&sw, plain, full);
    ws.frame_hook = create_sweep_step_;
    for (i = 0; i < 2000 && sw.next < sw.count; ++i) LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    ws.frame_hook = NULL;
    LNV_CHECK_EQ_INT((int)sw.next, (int)sw.count);
    LNV_CHECK(sw.failures >= (uint32_t)plain);
    LNV_CHECK_EQ_INT((int)sw.wrong_results, 0);
    poll_n(&f, 2);
    lnv_window_destroy(a);
    wd_step_("fx_destroy");
    fx_destroy_tracked_(&f, &tr);
}

/* ==== T5-PLAT-01 Part 2: Cross-window IME focus recovery ====================================== */

typedef struct ImeFocusSpy_ {
    int focus_gained_count;
    int empty_preedit_count;
    int non_empty_preedit_count;
} ImeFocusSpy_;

static void ime_focus_spy_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    ImeFocusSpy_ *s = (ImeFocusSpy_ *)user;
    LNV_UNUSED(ui);
    if (ev->type == LNV_UI_EVENT_FOCUS_GAINED) {
        s->focus_gained_count++;
    } else if (ev->type == LNV_UI_EVENT_TEXT_EDITING && ev->input != NULL) {
        const char *t = ev->input->u.editing.text;
        if (t == NULL || t[0] == '\0') s->empty_preedit_count++;
        else s->non_empty_preedit_count++;
    }
}

static bool app_text_field_equals_(LnvUi *ui, LnvNode tf, const char *expected)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    if (lnv_node_get(ui, tf, LNV_PROP_TEXT, &v) != LNV_OK) return false;
    if (v.type != LNV_VALUE_STRING) return false;
    if (expected == NULL || expected[0] == '\0') return v.u.str.len == 0u;
    return v.u.str.len == strlen(expected) && memcmp(v.u.str.ptr, expected, v.u.str.len) == 0;
}

static LnvEvent app_ime_ev_(LnvEventType type, uint32_t wid)
{
    LnvEvent e;
    memset(&e, 0, sizeof(e));
    e.type = type;
    e.window_id = wid;
    return e;
}

/* Regression for PR #316 review item 3 (KI-182):
 * Real App + Platform + UI + TextField event chain without manually calling set_text_input(true):
 * 1. Same window FOCUS_LOST clears old preedit and closes OS IME; FOCUS_GAINED restores IME
 *    without emitting spurious LNV_UI_EVENT_FOCUS_GAINED so subsequent text commits succeed.
 * 2. Rapidly switching between two independent LnvUi windows (A <-> B) restores each window's
 *    focused TextField IME cleanly with zero cross-bleed and old preedit cleared.
 * 3. Unfocused window or window focused on a non-text Button never steals focus or enables IME. */
static void test_cross_window_ime_focus_recovery(void)
{
    LnvTrackingAllocator tr;
    AppFx f;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *wa = NULL, *wb = NULL, *wc = NULL;
    LnvUi *uia = NULL, *uib = NULL, *uic = NULL;
    LnvNode tfa = {0u}, tfb = {0u}, btnc = {0u};
    ImeFocusSpy_ spya, spyb;
    LnvPlatform *plat;
    uint32_t ida, idb, idc;
    LnvEvent ev;
    int fg_a_before, fg_b_before, empty_a_before, empty_b_before;

    memset(&spya, 0, sizeof(spya));
    memset(&spyb, 0, sizeof(spyb));
    if (!fx_init_tracked_(&f, &tr, "conformance.app.cross_window_ime_focus_recovery")) return;
    plat = lnv_app_platform(f.app);

    wd.title = "IME Win A";
    wd.width = 320;
    wd.height = 200;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &wa) == LNV_OK && wa != NULL);
    wd.title = "IME Win B";
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &wb) == LNV_OK && wb != NULL);
    wd.title = "IME Win C";
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &wc) == LNV_OK && wc != NULL);

    uia = lnv_window_ui(wa);
    uib = lnv_window_ui(wb);
    uic = lnv_window_ui(wc);
    ida = lnv_window_id(wa);
    idb = lnv_window_id(wb);
    idc = lnv_window_id(wc);

    LNV_REQUIRE(lnv_ui_register_builtin_widgets(uia, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(uib, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(uic, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(uia, LNV_WIDGET_TEXT_FIELD, &tfa) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(uia, lnv_ui_root(uia), tfa) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(uib, LNV_WIDGET_TEXT_FIELD, &tfb) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(uib, lnv_ui_root(uib), tfb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(uic, LNV_WIDGET_BUTTON, &btnc) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(uic, lnv_ui_root(uic), btnc) == LNV_OK);

    LNV_CHECK_OK(lnv_node_on(uia, tfa, LNV_UI_EVENT_FOCUS_GAINED, 0u, ime_focus_spy_cb_, &spya, NULL));
    LNV_CHECK_OK(lnv_node_on(uia, tfa, LNV_UI_EVENT_TEXT_EDITING, LNV_HANDLER_PREVIEW, ime_focus_spy_cb_, &spya, NULL));
    LNV_CHECK_OK(lnv_node_on(uib, tfb, LNV_UI_EVENT_FOCUS_GAINED, 0u, ime_focus_spy_cb_, &spyb, NULL));
    LNV_CHECK_OK(lnv_node_on(uib, tfb, LNV_UI_EVENT_TEXT_EDITING, LNV_HANDLER_PREVIEW, ime_focus_spy_cb_, &spyb, NULL));

    /* Settle initial OS focus events, then establish clean focus on wA.tfa. */
    poll_n(&f, 3);
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_LOST, idb);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_LOST, idc);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_GAINED, ida);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);

    LNV_CHECK_OK(lnv_node_focus(uia, tfa, LNV_FOCUS_POINTER));
    poll_n(&f, 2);

    /* Part 1: Single-window composition -> FOCUS_LOST -> FOCUS_GAINED recovery (no manual set_text_input). */
    wd_step_("part 1: same-window FOCUS_LOST -> FOCUS_GAINED IME recovery");
    ev = app_ime_ev_(LNV_EVENT_TEXT_INPUT, ida);
    ev.u.text.text = "hi";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev = app_ime_ev_(LNV_EVENT_TEXT_EDITING, ida);
    ev.u.editing.text = "old_pre";
    ev.u.editing.cursor = 7;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK(app_text_field_equals_(uia, tfa, "hi"));
    LNV_CHECK(spya.non_empty_preedit_count >= 1);

    fg_a_before = spya.focus_gained_count;
    empty_a_before = spya.empty_preedit_count;
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_LOST, ida);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    /* Old preedit MUST have been cleared on FOCUS_LOST; logical focus stays on tfa. */
    LNV_CHECK(spya.empty_preedit_count > empty_a_before);
    LNV_CHECK(lnv_ui_focused(uia).id == tfa.id);

    /* Regain focus on the same window: must restore OS IME with 0 spurious FOCUS_GAINED. */
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_GAINED, ida);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK_EQ_INT(spya.focus_gained_count, fg_a_before);

    ev = app_ime_ev_(LNV_EVENT_TEXT_INPUT, ida);
    ev.u.text.text = "!";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK(app_text_field_equals_(uia, tfa, "hi!"));

    /* Part 2: Rapid A <-> B switching between two independent LnvUi windows. */
    wd_step_("part 2: rapid A <-> B independent LnvUi switching");
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_LOST, ida);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_GAINED, idb);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK_OK(lnv_node_focus(uib, tfb, LNV_FOCUS_POINTER));
    poll_n(&f, 2);
    ev = app_ime_ev_(LNV_EVENT_TEXT_INPUT, idb);
    ev.u.text.text = "B1";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev = app_ime_ev_(LNV_EVENT_TEXT_EDITING, idb);
    ev.u.editing.text = "b_pre";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK(app_text_field_equals_(uib, tfb, "B1"));

    fg_a_before = spya.focus_gained_count;
    fg_b_before = spyb.focus_gained_count;
    empty_b_before = spyb.empty_preedit_count;

    /* Switch B -> A: old B preedit cleared, stale B commit dropped, A IME restored automatically. */
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_LOST, idb);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev = app_ime_ev_(LNV_EVENT_TEXT_INPUT, idb);
    ev.u.text.text = "DROP_B";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_GAINED, ida);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK(spyb.empty_preedit_count > empty_b_before);
    LNV_CHECK_EQ_INT(spya.focus_gained_count, fg_a_before);

    ev = app_ime_ev_(LNV_EVENT_TEXT_INPUT, ida);
    ev.u.text.text = "A2";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK(app_text_field_equals_(uia, tfa, "hi!A2"));
    LNV_CHECK(app_text_field_equals_(uib, tfb, "B1"));

    /* Switch A -> B -> A rapidly. */
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_LOST, ida);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_GAINED, idb);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    ev = app_ime_ev_(LNV_EVENT_TEXT_INPUT, idb);
    ev.u.text.text = "B2";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK(app_text_field_equals_(uib, tfb, "B1B2"));
    LNV_CHECK_EQ_INT(spyb.focus_gained_count, fg_b_before);

    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_LOST, idb);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_GAINED, ida);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    ev = app_ime_ev_(LNV_EVENT_TEXT_INPUT, ida);
    ev.u.text.text = "A3";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK(app_text_field_equals_(uia, tfa, "hi!A2A3"));

    /* Part 3: Unfocused window and non-text Button window must NOT steal focus or enable IME. */
    wd_step_("part 3: unfocused and button-focused windows do not steal focus or enable IME");
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_LOST, ida);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_GAINED, idc);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK_EQ_U64(lnv_ui_focused(uic).id, 0u);
    ev = app_ime_ev_(LNV_EVENT_TEXT_INPUT, idc);
    ev.u.text.text = "NOPE";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK_EQ_U64(lnv_ui_focused(uic).id, 0u);

    LNV_CHECK_OK(lnv_node_focus(uic, btnc, LNV_FOCUS_POINTER));
    poll_n(&f, 2);
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_LOST, idc);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_GAINED, idc);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK_EQ_U64(lnv_ui_focused(uic).id, btnc.id);
    /* Still no active text input on wA/wB while wC has a Button focused. */
    ev = app_ime_ev_(LNV_EVENT_TEXT_INPUT, ida);
    ev.u.text.text = "DROP_A";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK(app_text_field_equals_(uia, tfa, "hi!A2A3"));

    lnv_window_destroy(wc);
    lnv_window_destroy(wb);
    lnv_window_destroy(wa);
    wd_step_("fx_destroy");
    fx_destroy_tracked_(&f, &tr);
}

/* ==== T5-UI-07 Step 3 Part 2: real native floating window host in LnvApp ====================== */

typedef struct DockFloatClickSpy_ {
    int clicks;
} DockFloatClickSpy_;

static void dock_float_btn_click_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DockFloatClickSpy_ *s = (DockFloatClickSpy_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (s != NULL) s->clicks++;
}

static uint32_t find_floating_window_id_from_stats_(LnvApp *app, uint32_t main_id, uint32_t ignore_id)
{
    LnvFrameStats stats[64];
    uint32_t n = lnv_app_frame_stats(app, stats, 64u);
    uint32_t i;
    for (i = n; i > 0u; --i) {
        uint32_t wid = stats[i - 1u].window_id;
        if (wid != 0u && wid != main_id && wid != ignore_id) return wid;
    }
    return 0u;
}

static void test_dock_space_floating_window_lifecycle(void)
{
    LnvTrackingAllocator tr;
    AppFx f;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *w = NULL;
    LnvUi *ui;
    LnvNode dock = {0u}, p_ed = {0u}, p_insp = {0u}, btn = {0u}, tf = {0u};
    LnvDockPanelDesc pd;
    DockFloatClickSpy_ spy;
    uint32_t main_id = 0u, float_id = 0u, float_id2 = 0u;
    bool is_fl = false, quit = false;
    LnvAllocStats st_before, st_after;
    int attempt;

    memset(&spy, 0, sizeof(spy));
    if (!fx_init_tracked_(&f, &tr, "conformance.app.dock_space_floating_window_lifecycle")) return;

    wd_step_("create main UI window + DockSpace");
    wd.title = "Lunivect DockSpace Host";
    wd.width = 480;
    wd.height = 320;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &w) == LNV_OK && w != NULL);
    main_id = lnv_window_id(w);
    ui = lnv_window_ui(w);
    LNV_REQUIRE(ui != NULL);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p_ed) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &p_insp) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(44.0f)));
    LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_CLICK, 0u, dock_float_btn_click_, &spy, NULL));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_REQUIRE(lnv_node_append(ui, p_insp, btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, p_insp, tf) == LNV_OK);

    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "editor"; pd.title_utf8 = "Editor"; pd.content = p_ed;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "inspector"; pd.title_utf8 = "Inspector"; pd.content = p_insp;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, "editor", LNV_DOCK_DROP_RIGHT, 0.35f));

    poll_n(&f, 2);

    /* 1. OOM during native floating window creation rolls back cleanly with zero leaks. The first round leaves the list of floating
     * windows, which the DockSpace keeps for the next one; the second leaves nothing more. */
    wd_step_("OOM rollback during float_panel");
    memset(&st_before, 0, sizeof(st_before));
    for (attempt = 0; attempt < 6; ++attempt) {
        LnvResult fr;
        if (attempt == 3) lnv_tracking_allocator_stats(&tr, &st_before);
        lnv_tracking_allocator_fail_after(&tr, attempt % 3);
        fr = lnv_dock_space_float_panel(ui, dock, "inspector", lnv_rect(60.0f, 60.0f, 320.0f, 220.0f));
        lnv_tracking_allocator_fail_after(&tr, -1);
        LNV_CHECK_EQ_INT(fr, LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_OK(lnv_dock_space_is_floating(ui, dock, "inspector", &is_fl));
        LNV_CHECK(!is_fl);
    }
    lnv_tracking_allocator_stats(&tr, &st_after);
    LNV_CHECK_EQ_U64(st_after.live_count, st_before.live_count);

    /* 2. Real native float -> independent swapchain presents frames + per-window input/DPI/focus/IME. */
    wd_step_("real float + independent swapchain render");
    LNV_CHECK_OK(lnv_dock_space_float_panel(ui, dock, "inspector", lnv_rect(80.0f, 80.0f, 320.0f, 220.0f)));
    LNV_CHECK_OK(lnv_dock_space_is_floating(ui, dock, "inspector", &is_fl));
    LNV_CHECK(is_fl);
    LNV_CHECK(lnv_ui_active_viewport(ui) != LNV_VIEWPORT_MAIN);
    poll_n(&f, 4);

    float_id = find_floating_window_id_from_stats_(f.app, main_id, 0u);
    LNV_REQUIRE(float_id != 0u);
    LNV_CHECK(lnv_window_from_id(f.app, float_id) == NULL); /* App-owned aux window is encapsulated */

    /* Push real resize + focus + click onto the floating OS window's window_id. */
    wd_step_("input + DPI + focus + IME on floating window");
    {
        LnvEvent ev;
        LnvPlatform *plat = lnv_app_platform(f.app);
        LnvRect bb = lnv_node_window_bounds(ui, btn);
        LNV_CHECK(bb.w >= 159.0f && bb.h >= 43.0f);

        memset(&ev, 0, sizeof(ev));
        ev.window_id = float_id;
        ev.type = LNV_EVENT_WINDOW_SCALE_CHANGED;
        ev.u.window.scale = 1.5f;
        LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));

        memset(&ev, 0, sizeof(ev));
        ev.window_id = float_id;
        ev.type = LNV_EVENT_WINDOW_FOCUS_GAINED;
        LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));

        /* Same coordinates pushed to main window must NOT click the floating button. */
        memset(&ev, 0, sizeof(ev));
        ev.window_id = main_id;
        ev.timestamp_ns = lnv_time_now_ns();
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
        ev.u.pointer.x = bb.x + 10.0f;
        ev.u.pointer.y = bb.y + 10.0f;
        ev.u.pointer.clicks = 1u;
        LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
        ev.type = LNV_EVENT_POINTER_UP;
        ev.u.pointer.buttons = 0u;
        LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
        poll_n(&f, 2);
        LNV_CHECK_EQ_INT(spy.clicks, 0);

        /* Same coordinates pushed to the floating window MUST route to floating viewport and click btn. */
        ev.window_id = float_id;
        ev.timestamp_ns = lnv_time_now_ns();
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
        LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
        ev.type = LNV_EVENT_POINTER_UP;
        ev.u.pointer.buttons = 0u;
        LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
        poll_n(&f, 3);
        LNV_CHECK_EQ_INT(spy.clicks, 1);

        /* So do the drags of other programs (RFC-0040 §6.1). */
        {
            static const char *const type[1] = { "text/plain" };
            LnvDropInput in = lnv_drop_input_default();
            LnvDropReply reply;
            LNV_CHECK_OK(lnv_app_enable_drag_drop(f.app, 0u));
            LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_DROP_TYPES, "text/plain"));
            LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_DROP, 0u, dock_float_btn_click_, &spy, NULL));
            in.types = type;
            in.type_count = 1u;
            in.position = lnv_vec2(bb.x + 10.0f, bb.y + 10.0f);
            in.window_id = main_id;
            lnv_app_drop_for_test_(f.app, &in, &reply);
            LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_NONE);
            in.window_id = float_id;
            lnv_app_drop_for_test_(f.app, &in, &reply);
            LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_COPY);
            in.phase = LNV_DROP_PHASE_LEAVE;
            lnv_app_drop_for_test_(f.app, &in, &reply);
            LNV_CHECK_EQ_INT(spy.clicks, 1);
        }

        /* Focusing TextField inside floating panel activates IME via set_text_input_viewport. */
        LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
        poll_n(&f, 2);
    }

    /* 3. Public redock back into main workspace destroys floating window & swapchain. */
    wd_step_("public dock_panel redock");
    LNV_CHECK_OK(lnv_dock_space_dock_panel(ui, dock, "inspector", "editor", LNV_DOCK_DROP_RIGHT, 0.35f));
    LNV_CHECK_OK(lnv_dock_space_is_floating(ui, dock, "inspector", &is_fl));
    LNV_CHECK(!is_fl);
    LNV_CHECK(lnv_ui_active_viewport(ui) == LNV_VIEWPORT_MAIN);
    poll_n(&f, 2);

    /* 4. Float again, then send OS WINDOW_CLOSE_REQUESTED on floating window -> auto-redocks without quitting app. */
    wd_step_("floating WINDOW_CLOSE_REQUESTED redocks without quit");
    LNV_CHECK_OK(lnv_dock_space_float_panel(ui, dock, "inspector", lnv_rect(100.0f, 100.0f, 300.0f, 200.0f)));
    poll_n(&f, 3);
    float_id2 = find_floating_window_id_from_stats_(f.app, main_id, float_id);
    LNV_REQUIRE(float_id2 != 0u);
    {
        LnvEvent cev;
        memset(&cev, 0, sizeof(cev));
        cev.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED;
        cev.window_id = float_id2;
        LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &cev));
        LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
        LNV_CHECK(!quit);
        poll_n(&f, 2);
        LNV_CHECK_OK(lnv_dock_space_is_floating(ui, dock, "inspector", &is_fl));
        LNV_CHECK(!is_fl);
    }

    /* 5. Float a third time and destroy main window while still floating -> clean teardown with zero leaks. */
    wd_step_("destroy main window with live floating viewport");
    LNV_CHECK_OK(lnv_dock_space_float_panel(ui, dock, "inspector", lnv_rect(120.0f, 120.0f, 280.0f, 180.0f)));
    poll_n(&f, 2);
    lnv_window_destroy(w);
    wd_step_("fx_destroy_tracked");
    fx_destroy_tracked_(&f, &tr);
}


typedef struct DirectDestroyOwnerCtx_ {
    LnvWindow *owner;
    LnvNode dock;
    bool redock_first;
    bool armed;
    int fired;
} DirectDestroyOwnerCtx_;

static void dock_direct_destroy_owner_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DirectDestroyOwnerCtx_ *c = (DirectDestroyOwnerCtx_ *)user;
    LNV_UNUSED(ev);
    if (c == NULL || !c->armed) return;
    c->armed = false;
    c->fired++;
    if (c->redock_first) {
        (void)lnv_dock_space_dock_panel(ui, c->dock, "inspector", "editor", LNV_DOCK_DROP_RIGHT, 0.4f);
    }
    if (c->owner != NULL) {
        lnv_window_destroy(c->owner);
        c->owner = NULL;
    }
}

static uint32_t count_stats_for_window_(LnvApp *app, uint32_t target_win_id)
{
    LnvFrameStats stats[64];
    size_t n = lnv_app_frame_stats(app, stats, 64u);
    size_t i;
    uint32_t c = 0u;
    for (i = 0u; i < n; ++i) {
        if (stats[i].window_id == target_win_id) c++;
    }
    return c;
}

/* Regression for PR #315 review items #1, #2, #3:
 * - Out-of-range float sizes (FLT_MAX, 0 default, <64 min) clamp safely in float before int32_t cast.
 * - Real OS window resize is reflected in lnv_dock_space_save_layout (and preserved when minimized).
 * - Destroying owner LnvWindow directly from a synchronous UI callback invoked OUTSIDE LnvApp's
 *   event loop (app->depth == 0, ui->callback_depth > 0) defers teardown safely with zero UAF/leaks. */
static void test_dock_space_floating_direct_ui_callback_destroy_owner(void)
{
    LnvTrackingAllocator tr;
    AppFx f;
    int mode;

    if (!fx_init_tracked_(&f, &tr, "conformance.app.dock_space_floating_direct_ui_callback_destroy_owner")) return;

    /* Part A: float bounds clamping (FLT_MAX, 0 default, <64) + real resize save_layout. */
    {
        LnvWindowDesc wd = lnv_window_desc_default();
        LnvWindow *w = NULL;
        LnvUi *ui = NULL;
        LnvNode dock = {0u}, p1 = {0u}, p2 = {0u};
        LnvDockPanelDesc pd;
        LnvStrBuf js;
        uint32_t main_id, fl_id;

        wd_step_("part A: bounds clamp and resized save_layout");
        wd.title = "Lunivect Float Bounds";
        wd.width = 400;
        wd.height = 300;
        wd.frame_mode = LNV_FRAME_ON_DEMAND;
        wd.ui = true;
        LNV_REQUIRE(lnv_window_create(f.app, &wd, &w) == LNV_OK && w != NULL);
        main_id = lnv_window_id(w);
        ui = lnv_window_ui(w);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(
            ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
        pd = lnv_dock_panel_desc_default();
        pd.panel_id = "editor"; pd.content = p1;
        LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        pd = lnv_dock_panel_desc_default();
        pd.panel_id = "inspector"; pd.content = p2;
        LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, "editor", LNV_DOCK_DROP_RIGHT, 0.4f));
        poll_n(&f, 2);

        /* FLT_MAX and 0x0 must not trigger float->int32 UB and must clamp safely. */
        LNV_CHECK_OK(lnv_dock_space_float_panel(ui, dock, "inspector", lnv_rect(10.0f, 10.0f, FLT_MAX, 1e20f)));
        poll_n(&f, 2);
        LNV_CHECK_OK(lnv_dock_space_dock_panel(ui, dock, "inspector", "editor", LNV_DOCK_DROP_RIGHT, 0.4f));
        poll_n(&f, 1);

        LNV_CHECK_OK(lnv_dock_space_float_panel(ui, dock, "inspector", lnv_rect(0.0f, 0.0f, 0.0f, 0.0f)));
        poll_n(&f, 3);
        fl_id = find_floating_window_id_from_stats_(f.app, main_id, 0u);
        LNV_REQUIRE(fl_id != 0u);

        /* Update secondary viewport metrics (as OS resize does) and verify save_layout emits current size. */
        {
            LnvViewportId fl_vp = lnv_ui_active_viewport(ui);
            LnvUiViewportMetrics vm = lnv_ui_viewport_metrics_default();
            LNV_REQUIRE(fl_vp != LNV_VIEWPORT_MAIN);
            vm.width = 444.0f;
            vm.height = 288.0f;
            vm.content_scale = 1.0f;
            LNV_CHECK_OK(lnv_ui_set_viewport_metrics(ui, fl_vp, &vm));
            lnv_strbuf_init(&js, lnv_default_allocator());
            LNV_CHECK_OK(lnv_dock_space_save_layout(ui, dock, &js));
            LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "\"w\":444,\"h\":288") != NULL);
            lnv_strbuf_destroy(&js);
        }
        lnv_window_destroy(w);
        poll_n(&f, 1);
    }

    /* Part B: mode 0 = destroy owner directly from float_panel's LAYOUT_CHANGE callback outside app loop
     * (app->depth == 0, ui->callback_depth > 0), then reap on next poll;
     * mode 1 = redock (close floating window) then destroy owner in callback, then destroy app directly
     * without calling poll again. */
    for (mode = 0; mode < 2; ++mode) {
        LnvWindowDesc wd = lnv_window_desc_default();
        LnvWindow *w = NULL;
        LnvUi *ui = NULL;
        LnvNode dock = {0u}, p1 = {0u}, p2 = {0u};
        LnvDockPanelDesc pd;
        DirectDestroyOwnerCtx_ dctx;

        wd_step_(mode == 0 ? "part B0: direct UI cb destroy owner + poll reap"
                           : "part B1: direct UI cb redock + destroy owner + app destroy");
        wd.title = "Lunivect Direct CB Destroy";
        wd.width = 360;
        wd.height = 240;
        wd.frame_mode = LNV_FRAME_ON_DEMAND;
        wd.ui = true;
        LNV_REQUIRE(lnv_window_create(f.app, &wd, &w) == LNV_OK && w != NULL);
        ui = lnv_window_ui(w);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(
            ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), dock) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
        pd = lnv_dock_panel_desc_default();
        pd.panel_id = "editor"; pd.content = p1;
        LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        pd = lnv_dock_panel_desc_default();
        pd.panel_id = "inspector"; pd.content = p2;
        LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, "editor", LNV_DOCK_DROP_RIGHT, 0.4f));
        /* Activate "editor" first so floating "inspector" fires ACTIVE_PANEL_CHANGE (and then LAYOUT_CHANGE). */
        LNV_CHECK_OK(lnv_dock_space_activate_panel(ui, dock, "editor"));
        poll_n(&f, 1);

        memset(&dctx, 0, sizeof(dctx));
        dctx.owner = w;
        dctx.dock = dock;
        dctx.redock_first = (mode == 1);
        dctx.armed = true;
        LNV_CHECK_OK(lnv_node_on(ui, dock, LNV_UI_EVENT_ACTIVE_PANEL_CHANGE, 0u,
                                 dock_direct_destroy_owner_cb_, &dctx, NULL));

        /* Direct call outside LnvApp event loop (app->depth == 0)! */
        LNV_CHECK_OK(lnv_dock_space_float_panel(ui, dock, "inspector", lnv_rect(40.0f, 40.0f, 260.0f, 180.0f)));
        LNV_CHECK_EQ_INT(dctx.fired, 1);
        if (mode == 0) {
            poll_n(&f, 2);
        }
    }

    wd_step_("fx_destroy_tracked");
    fx_destroy_tracked_(&f, &tr);
}


/* Regression for PR #315 review item #4:
 * Two top-level windows A and B coexist; A floats a panel. Closing A hides both A and its floating
 * window without quitting or affecting B; showing A restores both A and its floating window. */
static void test_dock_space_floating_owner_close_hide_restore(void)
{
    LnvTrackingAllocator tr;
    AppFx f;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *wa = NULL, *wb = NULL;
    LnvUi *uia = NULL;
    LnvNode dock = {0u}, p1 = {0u}, p2 = {0u};
    LnvDockPanelDesc pd;
    uint32_t id_a = 0u, id_b = 0u, id_fl = 0u;
    uint32_t fa_before, ffl_before, fb_before;
    uint32_t fa_after, ffl_after, fb_after;
    bool quit = false;
    LnvEvent ev;

    if (!fx_init_tracked_(&f, &tr, "conformance.app.dock_space_floating_owner_close_hide_restore")) return;

    wd_step_("create top-level windows A (DockSpace) and B");
    wd.title = "Lunivect Owner A";
    wd.width = 400;
    wd.height = 280;
    wd.frame_mode = LNV_FRAME_CONTINUOUS;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &wa) == LNV_OK && wa != NULL);
    id_a = lnv_window_id(wa);
    uia = lnv_window_ui(wa);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
        uia, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

    wd.title = "Lunivect Sibling B";
    wd.width = 320;
    wd.height = 240;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &wb) == LNV_OK && wb != NULL);
    id_b = lnv_window_id(wb);

    LNV_REQUIRE(lnv_node_create(uia, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(uia, lnv_ui_root(uia), dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(uia, LNV_WIDGET_PANEL, &p1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(uia, LNV_WIDGET_PANEL, &p2) == LNV_OK);
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "editor"; pd.content = p1;
    LNV_CHECK_OK(lnv_dock_space_add_panel(uia, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "inspector"; pd.content = p2;
    LNV_CHECK_OK(lnv_dock_space_add_panel(uia, dock, &pd, "editor", LNV_DOCK_DROP_RIGHT, 0.4f));
    LNV_CHECK_OK(lnv_dock_space_float_panel(uia, dock, "inspector", lnv_rect(60.0f, 60.0f, 260.0f, 180.0f)));
    poll_n(&f, 3);
    id_fl = find_floating_window_id_from_stats_(f.app, id_a, id_b);
    LNV_REQUIRE(id_fl != 0u && id_fl != id_a && id_fl != id_b);

    /* Close A via WINDOW_CLOSE_REQUESTED -> app must NOT quit (B is visible); A and A's floating
     * window must BOTH stop rendering while B keeps presenting. */
    wd_step_("close A hides A and A's floating window, B unaffected");
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED;
    ev.window_id = id_a;
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(!quit);
    fa_before = count_stats_for_window_(f.app, id_a);
    ffl_before = count_stats_for_window_(f.app, id_fl);
    fb_before = count_stats_for_window_(f.app, id_b);
    poll_n(&f, 3);
    fa_after = count_stats_for_window_(f.app, id_a);
    ffl_after = count_stats_for_window_(f.app, id_fl);
    fb_after = count_stats_for_window_(f.app, id_b);
    LNV_CHECK_EQ_U64(fa_after, fa_before);
    LNV_CHECK_EQ_U64(ffl_after, ffl_before);
    LNV_CHECK(fb_after > fb_before);

    /* Restore A via lnv_platform_window_show + WINDOW_SHOWN -> A AND A's floating window resume rendering! */
    wd_step_("restore A shows A and its floating window again");
    (void)lnv_platform_window_show(lnv_window_platform(wa));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_SHOWN;
    ev.window_id = id_a;
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &ev));
    poll_n(&f, 3);
    LNV_CHECK(count_stats_for_window_(f.app, id_a) > fa_after);
    LNV_CHECK(count_stats_for_window_(f.app, id_fl) > ffl_after);

    lnv_window_destroy(wa);
    lnv_window_destroy(wb);
    wd_step_("fx_destroy_tracked");
    fx_destroy_tracked_(&f, &tr);
}


typedef struct DirectAppReentCtx_ {
    LnvApp *app;
    LnvWindow *owner;
    bool armed;
    bool destroy_owner_only;
    LnvResult poll_res;
    LnvResult run_res;
    bool destroy_rejected;
    int fired;
} DirectAppReentCtx_;

static void dock_direct_app_reent_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DirectAppReentCtx_ *c = (DirectAppReentCtx_ *)user;
    bool q = false;
    const char *err = NULL;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (c == NULL || !c->armed) return;
    c->armed = false;
    c->fired++;
    if (c->destroy_owner_only) {
        if (c->owner != NULL) {
            lnv_window_destroy(c->owner);
            c->owner = NULL;
        }
        return;
    }
    /* Direct non-App UI callback (app->depth == 0, ui->callback_depth > 0):
     * poll, run, and destroy MUST all fail with LNV_ERR_PRECONDITION without side effects. */
    c->poll_res = lnv_app_poll(c->app, &q);
    c->run_res = lnv_app_run(c->app);
    lnv_context_clear_error(lnv_app_context(c->app));
    lnv_app_destroy(c->app);
    err = lnv_context_last_error(lnv_app_context(c->app));
    c->destroy_rejected = (err != NULL && strstr(err, "lnv_app_destroy") != NULL);
}

/* Regression for PR #315 review round 2 (KI-181):
 * 1. Direct non-App UI callback calling lnv_app_poll / lnv_app_run / lnv_app_destroy must be
 *    rejected with LNV_ERR_PRECONDITION without corrupting or forcing teardown while UI is busy.
 * 2. After the last owner window is deferred-destroyed inside a direct UI callback, lnv_app_run
 *    must reap it and return immediately (never sleeping with timeout=-1), while manual
 *    zero-window lnv_app_poll continues to work (RFC-0026). */
static void test_dock_space_direct_ui_cb_reentrancy_and_run_exit(void)
{
    LnvTrackingAllocator tr;
    AppFx f;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *w = NULL;
    LnvUi *ui = NULL;
    LnvNode dock = {0u}, p1 = {0u}, p2 = {0u};
    LnvDockPanelDesc pd;
    DirectAppReentCtx_ rctx;
    int64_t t0, elapsed;
    bool quit = false;

    if (!fx_init_tracked_(&f, &tr, "conformance.app.dock_space_direct_ui_cb_reentrancy_and_run_exit")) return;

    /* 1. Direct UI callback re-entering poll / run / destroy. */
    wd_step_("part 1: direct UI cb reentrancy guard for poll/run/destroy");
    wd.title = "Lunivect Direct App Reent";
    wd.width = 360;
    wd.height = 240;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &w) == LNV_OK && w != NULL);
    ui = lnv_window_ui(w);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "editor"; pd.content = p1;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "inspector"; pd.content = p2;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, "editor", LNV_DOCK_DROP_RIGHT, 0.4f));
    LNV_CHECK_OK(lnv_dock_space_activate_panel(ui, dock, "editor"));
    poll_n(&f, 1);

    memset(&rctx, 0, sizeof(rctx));
    rctx.app = f.app;
    rctx.owner = w;
    rctx.armed = true;
    rctx.destroy_owner_only = false;
    LNV_CHECK_OK(lnv_node_on(ui, dock, LNV_UI_EVENT_ACTIVE_PANEL_CHANGE, 0u,
                             dock_direct_app_reent_cb_, &rctx, NULL));

    LNV_CHECK_OK(lnv_dock_space_float_panel(ui, dock, "inspector", lnv_rect(40.0f, 40.0f, 260.0f, 180.0f)));
    LNV_CHECK_EQ_INT(rctx.fired, 1);
    LNV_CHECK_EQ_INT(rctx.poll_res, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(rctx.run_res, LNV_ERR_PRECONDITION);
    LNV_CHECK(rctx.destroy_rejected);
    /* App and window remain intact after rejected re-entrant destroy/run/poll. */
    poll_n(&f, 2);
    LNV_CHECK_OK(lnv_dock_space_dock_panel(ui, dock, "inspector", "editor", LNV_DOCK_DROP_RIGHT, 0.4f));
    LNV_CHECK_OK(lnv_dock_space_activate_panel(ui, dock, "editor"));
    poll_n(&f, 1);

    /* 2. Defer-destroy the last owner window in a direct UI callback, then call lnv_app_run
     *    with NO external wake/quit: run must reap and return immediately (no -1 sleep). */
    wd_step_("part 2: deferred last-owner destroy then lnv_app_run exits without sleeping");
    rctx.destroy_owner_only = true;
    rctx.armed = true;
    rctx.fired = 0;
    LNV_CHECK_OK(lnv_dock_space_float_panel(ui, dock, "inspector", lnv_rect(60.0f, 60.0f, 260.0f, 180.0f)));
    LNV_CHECK_EQ_INT(rctx.fired, 1);
    t0 = lnv_time_now_ns();
    LNV_CHECK_OK(lnv_app_run(f.app));
    elapsed = lnv_time_now_ns() - t0;
    LNV_CHECK(elapsed < 2 * LNV_NS_PER_SEC);
    /* Zero-window manual lnv_app_poll remains non-blocking and succeeds (RFC-0026). */
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(!quit);

    wd_step_("fx_destroy_tracked");
    fx_destroy_tracked_(&f, &tr);
}

/* T5-UI-07 Step 3 Part 3: real LnvApp native floating window restoration via lnv_dock_space_load_layout,
 * effective moved position/size persistence (with Wayland/host degradation), and OOM atomic rollback. */
static void test_dock_space_floating_load_layout_and_position(void)
{
    LnvTrackingAllocator tr;
    AppFx f;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *w = NULL;
    LnvUi *ui = NULL;
    LnvNode dock = {0u}, p1 = {0u}, p2 = {0u}, p3 = {0u}, fl_btn = {0u};
    LnvDockPanelDesc pd;
    LnvStrBuf saved, check_sb;
    uint32_t main_id = 0u, fl_id1 = 0u, fl_id2 = 0u;
    bool is_fl = false;
    int clicked = 0;
    int k;

    if (!fx_init_tracked_(&f, &tr, "conformance.app.dock_space_floating_load_layout_and_position")) return;

    wd.title = "Lunivect Floating Load Layout";
    wd.width = 480;
    wd.height = 320;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &w) == LNV_OK && w != NULL);
    main_id = lnv_window_id(w);
    ui = lnv_window_ui(w);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p3) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &fl_btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_string(ui, fl_btn, LNV_PROP_TEXT, "Restored") == LNV_OK);
    LNV_REQUIRE(lnv_node_set_length(ui, fl_btn, LNV_PROP_WIDTH, lnv_length_dp(120.0f)) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_length(ui, fl_btn, LNV_PROP_HEIGHT, lnv_length_dp(36.0f)) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, p2, fl_btn) == LNV_OK);
    {
        DockFloatClickSpy_ spy = {0};
        LNV_CHECK_OK(lnv_node_on(ui, fl_btn, LNV_UI_EVENT_CLICK, 0u, dock_float_btn_click_, &spy, NULL));
        (void)clicked;

        pd = lnv_dock_panel_desc_default();
        pd.panel_id = "editor"; pd.content = p1;
        LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        pd = lnv_dock_panel_desc_default();
        pd.panel_id = "inspector"; pd.content = p2;
        LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, "editor", LNV_DOCK_DROP_RIGHT, 0.35f));
        pd = lnv_dock_panel_desc_default();
        pd.panel_id = "console"; pd.content = p3;
        LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, "editor", LNV_DOCK_DROP_BOTTOM, 0.3f));

        lnv_strbuf_init(&saved, lnv_default_allocator());
        lnv_strbuf_init(&check_sb, lnv_default_allocator());

        /* 1. Float inspector at an in-display virtual desktop position (or negative hint on Wayland),
         *    verify UI scale / DIP WINDOW_MOVED never corrupt virtual desktop position, and check exact
         *    virtual desktop coordinate roundtrip through save_layout -> redock -> load_layout! */
        wd_step_("float inspector, verify virtual desktop coordinates across save/restore");
        {
            LnvPlatform *plat = lnv_app_platform(f.app);
            LnvPlatformCapsEx caps_ex = lnv_platform_caps_ex_default();
            bool has_pos = (lnv_platform_caps_ex(plat, &caps_ex) == LNV_OK && caps_ex.window_position);
            int32_t target_x = -240, target_y = 120;
            LnvViewportId fl_vp;
            float scales[2] = {1.5f, 2.0f};
            int si;

            if (has_pos && lnv_platform_display_count(plat) > 0u) {
                LnvDisplayInfoEx dex = lnv_display_info_ex_default();
                if (lnv_platform_display_info_ex(plat, 0u, &dex) == LNV_OK && dex.usable_w > 400 && dex.usable_h > 300) {
                    target_x = dex.usable_x + 120;
                    target_y = dex.usable_y + 100;
                } else {
                    target_x = 120;
                    target_y = 100;
                }
            }

            LNV_CHECK_OK(lnv_dock_space_float_panel(ui, dock, "inspector",
                                                    lnv_rect((float)target_x, (float)target_y, 320.0f, 220.0f)));
            poll_n(&f, 2);
            fl_id1 = find_floating_window_id_from_stats_(f.app, main_id, 0u);
            LNV_REQUIRE(fl_id1 != 0u);
            fl_vp = lnv_ui_active_viewport(ui);
            LNV_REQUIRE(fl_vp != LNV_VIEWPORT_MAIN);

            for (si = 0; si < 2; ++si) {
                LnvUiViewportMetrics vm = lnv_ui_viewport_metrics_default();
                LnvEvent ev;
                vm.width = 360.0f;
                vm.height = 240.0f;
                vm.content_scale = scales[si];
                LNV_CHECK_OK(lnv_ui_set_viewport_metrics(ui, fl_vp, &vm));
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_WINDOW_MOVED;
                ev.window_id = fl_id1;
                ev.u.window.x = (si == 0) ? -180 : 240;
                ev.u.window.y = (si == 0) ? 95 : 135;
                LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
                poll_n(&f, 1);
                LNV_CHECK_OK(lnv_dock_space_save_layout(ui, dock, &saved));
                LNV_CHECK(strstr(lnv_strbuf_cstr(&saved), "\"floating\":[{") != NULL);
                LNV_CHECK(strstr(lnv_strbuf_cstr(&saved), "\"inspector\"") != NULL);
                if (!has_pos) {
                    /* Wayland/host without global positioning keeps the last placement hint (-240, 120);
                     * DIP WINDOW_MOVED must NOT overwrite virtual desktop coordinates (RFC-0023 §2.7). */
                    LNV_CHECK(strstr(lnv_strbuf_cstr(&saved), "\"x\":-240,\"y\":120") != NULL);
                } else {
                    /* On platforms with global positioning, saved x/y must match actual virtual desktop origin
                     * without scale distortion (allow small WM frame decoration offset on X11, exact on Win32/macOS). */
                    char exp_xy[64];
                    snprintf(exp_xy, sizeof(exp_xy), "\"x\":%d,\"y\":%d", (int)target_x, (int)target_y);
#if defined(_WIN32) || defined(__APPLE__)
                    LNV_CHECK(strstr(lnv_strbuf_cstr(&saved), exp_xy) != NULL);
#else
                    if (strstr(lnv_strbuf_cstr(&saved), exp_xy) == NULL) {
                        /* Some X11 WMs adjust initial placement by frame insets; verify roundtrip below. */
                        LNV_CHECK(strstr(lnv_strbuf_cstr(&saved), "\"x\":") != NULL);
                    }
#endif
                }
            }
        }

        /* 2. Redock inspector so 0 floating windows exist, then restore via load_layout! */
        wd_step_("redock and restore floating window via load_layout");
        LNV_CHECK_OK(lnv_dock_space_dock_panel(ui, dock, "inspector", "editor", LNV_DOCK_DROP_RIGHT, 0.35f));
        poll_n(&f, 1);
        LNV_CHECK_OK(lnv_dock_space_is_floating(ui, dock, "inspector", &is_fl));
        LNV_CHECK(!is_fl);

        /* 3. OOM sweep on native floating load_layout: every OOM leaves inspector docked with zero leaks. */
        wd_step_("OOM sweep on native floating load_layout");
        for (k = 0; k < 16; ++k) {
            LnvResult lr;
            lnv_tracking_allocator_fail_after(&tr, (size_t)k);
            lr = lnv_dock_space_load_layout(ui, dock, lnv_strbuf_cstr(&saved), saved.len);
            lnv_tracking_allocator_fail_after(&tr, SIZE_MAX);
            if (lr == LNV_ERR_OUT_OF_MEMORY) {
                LNV_CHECK_OK(lnv_dock_space_is_floating(ui, dock, "inspector", &is_fl));
                LNV_CHECK(!is_fl);
            } else {
                LNV_CHECK_OK(lr);
                break;
            }
        }
        LNV_CHECK_OK(lnv_dock_space_is_floating(ui, dock, "inspector", &is_fl));
        if (!is_fl) {
            LNV_CHECK_OK(lnv_dock_space_load_layout(ui, dock, lnv_strbuf_cstr(&saved), saved.len));
            LNV_CHECK_OK(lnv_dock_space_is_floating(ui, dock, "inspector", &is_fl));
        }
        LNV_CHECK(is_fl);
        poll_n(&f, 2);
        fl_id2 = find_floating_window_id_from_stats_(f.app, main_id, fl_id1);
        LNV_REQUIRE(fl_id2 != 0u);
        /* Verify restored floating window landed at the saved virtual desktop coordinates! */
        {
            LnvPlatformCapsEx caps_ex = lnv_platform_caps_ex_default();
            bool has_pos = (lnv_platform_caps_ex(lnv_app_platform(f.app), &caps_ex) == LNV_OK &&
                            caps_ex.window_position);
            LNV_CHECK_OK(lnv_dock_space_save_layout(ui, dock, &check_sb));
            if (has_pos) {
                /* Parse `"x":<num>,"y":<num>` from saved and check_sb and confirm virtual desktop coords roundtrip. */
                const char *sx = strstr(lnv_strbuf_cstr(&saved), "\"x\":");
                const char *cx = strstr(lnv_strbuf_cstr(&check_sb), "\"x\":");
                LNV_REQUIRE(sx != NULL && cx != NULL);
                {
                    int sxv = 0, syv = 0, cxv = 0, cyv = 0;
                    LNV_REQUIRE(sscanf(sx, "\"x\":%d,\"y\":%d", &sxv, &syv) == 2);
                    LNV_REQUIRE(sscanf(cx, "\"x\":%d,\"y\":%d", &cxv, &cyv) == 2);
                    /* Windows/macOS restore exact coordinates; only X11 WMs may add minor frame offsets. */
#if defined(_WIN32) || defined(__APPLE__)
                    LNV_CHECK_EQ_INT(cxv, sxv);
                    LNV_CHECK_EQ_INT(cyv, syv);
#else
                    LNV_CHECK(abs(cxv - sxv) <= 2 && abs(cyv - syv) <= 2);
#endif
                }
            } else {
                LNV_CHECK(strstr(lnv_strbuf_cstr(&check_sb), "\"x\":-240,\"y\":120") != NULL);
            }
        }

        /* 4. Restored floating window genuinely receives pointer input and renders live! */
        wd_step_("verify restored native floating window receives real click");
        {
            LnvPlatform *plat = lnv_app_platform(f.app);
            LnvRect br = lnv_node_window_bounds(ui, fl_btn);
            LnvEvent ev;
            LNV_CHECK(br.w > 0.0f && br.h > 0.0f);
            memset(&ev, 0, sizeof(ev));
            ev.window_id = fl_id2;
            ev.timestamp_ns = lnv_time_now_ns();
            ev.type = LNV_EVENT_POINTER_DOWN;
            ev.u.pointer.pointer_id = 1u;
            ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
            ev.u.pointer.button = LNV_BUTTON_LEFT;
            ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
            ev.u.pointer.x = br.x + br.w * 0.5f;
            ev.u.pointer.y = br.y + br.h * 0.5f;
            ev.u.pointer.clicks = 1u;
            LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
            ev.type = LNV_EVENT_POINTER_UP;
            ev.u.pointer.buttons = 0u;
            LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
            poll_n(&f, 3);
            LNV_CHECK_EQ_INT(spy.clicks, 1);
        }

        /* 5. Reloading invalid JSON while floating keeps restored floating window alive and unchanged. */
        {
            const char *bad_fl =
                "{\"version\":1,\"root\":null,\"floating\":[{\"x\":999999,\"y\":0,\"w\":300,\"h\":200,\"root\":{\"type\":\"tabs\",\"panels\":[\"editor\"]}}]}";
            LNV_CHECK_OK(lnv_dock_space_save_layout(ui, dock, &check_sb));
            LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(ui, dock, bad_fl, strlen(bad_fl)), LNV_ERR_INVALID_DATA);
            LNV_CHECK_OK(lnv_dock_space_is_floating(ui, dock, "inspector", &is_fl));
            LNV_CHECK(is_fl);
        }

        lnv_strbuf_destroy(&check_sb);
        lnv_strbuf_destroy(&saved);
        lnv_window_destroy(w);
        poll_n(&f, 1);
    }

    wd_step_("fx_destroy_tracked");
    fx_destroy_tracked_(&f, &tr);
}

typedef struct NativeStaleTextSwitchCtx_ {
    LnvUi *ui;
    LnvNode switch_to;
    uint32_t trigger_wid;
    bool armed;
    int fired;
} NativeStaleTextSwitchCtx_;

static bool native_stale_text_event_hook_(void *user, LnvApp *app, const LnvEvent *ev)
{
    NativeStaleTextSwitchCtx_ *c = (NativeStaleTextSwitchCtx_ *)user;
    LNV_UNUSED(app);
    if (c != NULL && c->armed && ev->type == LNV_EVENT_KEY_DOWN && ev->window_id == c->trigger_wid) {
        c->armed = false;
        c->fired++;
        /* Focus switches from floating TextField A to main TextField B AFTER A's native TEXT_INPUT
         * has already been queued into ui, BEFORE lnv_ui_update() drains the queue! */
        (void)lnv_node_focus(c->ui, c->switch_to, LNV_FOCUS_PROGRAM);
        return true;
    }
    return false;
}

typedef struct AppRootTextSpy_ {
    int text_hits;
    int edit_hits;
} AppRootTextSpy_;

static void app_root_text_spy_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    AppRootTextSpy_ *s = (AppRootTextSpy_ *)user;
    LNV_UNUSED(ui);
    if (ev->type == LNV_UI_EVENT_TEXT_INPUT) s->text_hits++;
    else if (ev->type == LNV_UI_EVENT_TEXT_EDITING) s->edit_hits++;
}

/* Regression for PR #316 review round 2 (KI-182):
 * Native App/Platform->UI boundary must drop stale TEXT_INPUT/TEXT_EDITING when focus shifts
 * between UI enqueue and lnv_ui_update (or when the source window has no active IME session),
 * never falling back to an unfocused viewport root (even if that root is a TextField or has a
 * root-level text handler) and never bleeding into the newly focused TextField. */
static void test_native_text_input_stale_between_enqueue_and_update(void)
{
    LnvTrackingAllocator tr;
    AppFx f;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *w = NULL;
    LnvUi *ui = NULL;
    LnvNode dock = {0u}, tf_main = {0u}, tf_float = {0u};
    LnvDockPanelDesc pd;
    LnvPlatform *plat;
    uint32_t main_id = 0u, float_id = 0u;
    NativeStaleTextSwitchCtx_ sw;
    AppRootTextSpy_ root_spy;
    LnvEvent ev;

    memset(&sw, 0, sizeof(sw));
    memset(&root_spy, 0, sizeof(root_spy));
    if (!fx_init_tracked_(&f, &tr, "conformance.app.native_text_input_stale_between_enqueue_and_update")) return;
    plat = lnv_app_platform(f.app);

    wd.title = "Native Stale Text Main";
    wd.width = 420;
    wd.height = 280;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &w) == LNV_OK && w != NULL);
    main_id = lnv_window_id(w);
    ui = lnv_window_ui(w);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf_main) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf_float) == LNV_OK);

    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "main_tf";
    pd.content = tf_main;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "float_tf";
    pd.content = tf_float;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, "main_tf", LNV_DOCK_DROP_RIGHT, 0.4f));
    LNV_CHECK_OK(lnv_dock_space_float_panel(ui, dock, "float_tf", lnv_rect(40.0f, 40.0f, 240.0f, 140.0f)));
    poll_n(&f, 3);
    float_id = find_floating_window_id_from_stats_(f.app, main_id, 0u);
    LNV_REQUIRE(float_id != 0u);

    LNV_CHECK_OK(lnv_node_on(ui, lnv_ui_root(ui), LNV_UI_EVENT_TEXT_INPUT, LNV_HANDLER_PREVIEW,
                             app_root_text_spy_cb_, &root_spy, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, tf_float, LNV_UI_EVENT_TEXT_INPUT, LNV_HANDLER_PREVIEW,
                             app_root_text_spy_cb_, &root_spy, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, tf_float, LNV_UI_EVENT_TEXT_EDITING, LNV_HANDLER_PREVIEW,
                             app_root_text_spy_cb_, &root_spy, NULL));

    /* Establish active IME on floating window tf_float. */
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_GAINED, float_id);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK_OK(lnv_node_focus(ui, tf_float, LNV_FOCUS_POINTER));
    poll_n(&f, 2);
    ev = app_ime_ev_(LNV_EVENT_TEXT_INPUT, float_id);
    ev.u.text.text = "A";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK(app_text_field_equals_(ui, tf_float, "A"));

    /* Queue native TEXT_INPUT("STALE") for float_id followed by a trigger KEY_DOWN that switches
     * focus to tf_main during drain (BEFORE lnv_ui_update runs!). */
    sw.ui = ui;
    sw.switch_to = tf_main;
    sw.trigger_wid = main_id;
    sw.armed = true;
    f.event_hook = native_stale_text_event_hook_;
    f.event_hook_user = &sw;
    root_spy.text_hits = 0;
    root_spy.edit_hits = 0;

    ev = app_ime_ev_(LNV_EVENT_TEXT_EDITING, float_id);
    ev.u.editing.text = "STALE_PRE";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev = app_ime_ev_(LNV_EVENT_TEXT_INPUT, float_id);
    ev.u.text.text = "STALE";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev = app_ime_ev_(LNV_EVENT_KEY_DOWN, main_id);
    ev.u.key.key = LNV_KEY_F1;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    f.event_hook = NULL;
    f.event_hook_user = NULL;

    LNV_CHECK_EQ_INT(sw.fired, 1);
    LNV_CHECK_EQ_INT(root_spy.text_hits, 0);
    LNV_CHECK_EQ_INT(root_spy.edit_hits, 0);
    LNV_CHECK(app_text_field_equals_(ui, tf_float, "A"));
    LNV_CHECK(app_text_field_equals_(ui, tf_main, ""));

    /* Fresh commit on tf_main succeeds cleanly once main_id has OS focus. */
    ev = app_ime_ev_(LNV_EVENT_WINDOW_FOCUS_GAINED, main_id);
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    ev = app_ime_ev_(LNV_EVENT_TEXT_INPUT, main_id);
    ev.u.text.text = "B";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    LNV_CHECK(app_text_field_equals_(ui, tf_main, "B"));
    LNV_CHECK(app_text_field_equals_(ui, tf_float, "A"));

    lnv_window_destroy(w);
    wd_step_("fx_destroy_tracked");
    fx_destroy_tracked_(&f, &tr);
}

static LnvDisplayInfoEx mk_disp_(uint32_t id, int32_t x, int32_t y, int32_t w, int32_t h,
                                 int32_t ux, int32_t uy, int32_t uw, int32_t uh,
                                 float content_scale, float coord_scale, bool primary)
{
    LnvDisplayInfoEx d = lnv_display_info_ex_default();
    d.id = id;
    d.desktop_x = x; d.desktop_y = y; d.desktop_w = w; d.desktop_h = h;
    d.usable_x = ux; d.usable_y = uy; d.usable_w = uw; d.usable_h = uh;
    d.pixel_w = w; d.pixel_h = h;
    d.content_scale = content_scale;
    d.coord_scale = coord_scale;
    d.primary = primary;
    return d;
}

/* Pure placement unit test (RFC-0023 §2.7 erratum, KI-403): no windowing system required.
 * Covers: (1) 200% secondary / 100% primary bit-exact virtual desktop roundtrip;
 *         (2) left and top negative-origin monitors;
 *         (3) removed display / off-screen clamping accounting for outer-frame borders (`y >= usable_y + top`);
 *         (4) y = 0 with no upper screen -> clamped to top border; y = 0 with upper screen -> NOT clamped
 *             and target display chosen by largest full-window intersection area;
 *         (5) usable area starting at y = 40;
 *         (6) cross-display straddling preserved without snapping;
 *         (7) 100% -> 150% scale change preserving desktop x/y and DIP w/h. */
static void test_floating_placement_mixed_dpi_and_clamp(void)
{
    LnvAppFloatingPlacement_ pl;
    const LnvAppWindowBordersDip_ b_default = {32.0f, 0.0f, 0.0f, 0.0f};
    const LnvAppWindowBordersDip_ b_win = {30.0f, 8.0f, 8.0f, 8.0f};

    /* 1. Source screen 200% [1920, 5760) x [0, 2160), creation/primary screen 100% [0, 1920) x [0, 1080):
     *    desktop x=2400, y=200 must roundtrip bit-for-bit without being divided/multiplied by scale! */
    {
        LnvDisplayInfoEx ds[2];
        ds[0] = mk_disp_(1u, 0, 0, 1920, 1080, 0, 0, 1920, 1040, 1.0f, 1.0f, true);
        ds[1] = mk_disp_(2u, 1920, 0, 3840, 2160, 1920, 0, 3840, 2080, 2.0f, 2.0f, false);
        lnv_app_resolve_floating_placement_(lnv_rect(2400.0f, 200.0f, 400.0f, 300.0f), 1.0f, 16384u,
                                            &b_win, ds, 2u, &pl);
        LNV_CHECK_EQ_INT(pl.desktop_x, 2400);
        LNV_CHECK_EQ_INT(pl.desktop_y, 200);
        LNV_CHECK_EQ_INT(pl.width_dip, 400);
        LNV_CHECK_EQ_INT(pl.height_dip, 300);
        LNV_CHECK(!pl.clamped_to_display);
        LNV_CHECK(fabsf(pl.target_content_scale - 2.0f) < 1e-4f);
    }

    /* 2. Left negative-origin [-1920, 0) and top negative-origin [0, -1080) displays. */
    {
        LnvDisplayInfoEx ds[3];
        ds[0] = mk_disp_(1u, 0, 0, 1920, 1080, 0, 0, 1920, 1040, 1.0f, 1.0f, true);
        ds[1] = mk_disp_(2u, -1920, 0, 1920, 1080, -1920, 0, 1920, 1040, 1.5f, 1.5f, false);
        ds[2] = mk_disp_(3u, 0, -1080, 1920, 1080, 0, -1080, 1920, 1080, 1.25f, 1.25f, false);

        lnv_app_resolve_floating_placement_(lnv_rect(-1200.0f, 120.0f, 360.0f, 240.0f), 1.0f, 16384u,
                                            &b_win, ds, 3u, &pl);
        LNV_CHECK_EQ_INT(pl.desktop_x, -1200);
        LNV_CHECK_EQ_INT(pl.desktop_y, 120);
        LNV_CHECK(!pl.clamped_to_display);
        LNV_CHECK(fabsf(pl.target_content_scale - 1.5f) < 1e-4f);

        lnv_app_resolve_floating_placement_(lnv_rect(200.0f, -800.0f, 360.0f, 240.0f), 1.0f, 16384u,
                                            &b_win, ds, 3u, &pl);
        LNV_CHECK_EQ_INT(pl.desktop_x, 200);
        LNV_CHECK_EQ_INT(pl.desktop_y, -800);
        LNV_CHECK(!pl.clamped_to_display);
        LNV_CHECK(fabsf(pl.target_content_scale - 1.25f) < 1e-4f);
    }

    /* 3. Removed display / off-screen coordinates clamped into nearest display's usable rect with
     *    outer-frame borders inside (`x >= usable_x + left`, `y >= usable_y + top`). */
    {
        LnvDisplayInfoEx ds[2];
        /* Secondary screen [1920, 5760) was unplugged; only primary [0, 1920)x[40, 1040) remains. */
        ds[0] = mk_disp_(1u, 0, 0, 1920, 1080, 0, 40, 1920, 1000, 1.0f, 1.0f, true);
        lnv_app_resolve_floating_placement_(lnv_rect(3200.0f, 200.0f, 400.0f, 300.0f), 1.0f, 16384u,
                                            &b_default, ds, 1u, &pl);
        LNV_CHECK(pl.clamped_to_display);
        LNV_CHECK(pl.desktop_x >= 0 && pl.desktop_x + pl.width_dip <= 1920);
        LNV_CHECK(pl.desktop_y >= 40 + 32 && pl.desktop_y + pl.height_dip <= 1040);

        /* Usable area starting at y = 40: client y = 40 places titlebar [8, 40) above usable rect,
         * so it must be pulled down to 40 + top_border (72). */
        lnv_app_resolve_floating_placement_(lnv_rect(100.0f, 40.0f, 400.0f, 300.0f), 1.0f, 16384u,
                                            &b_default, ds, 1u, &pl);
        LNV_CHECK(pl.clamped_to_display);
        LNV_CHECK_EQ_INT(pl.desktop_x, 100);
        LNV_CHECK_EQ_INT(pl.desktop_y, 72);

        /* With two monitors (left [-1920, 0) and right [0, 1920)), an off-screen point far to the left
         * (-4000, -500) must clamp onto the NEARER left monitor with frame borders inside (`ux + left`, `uy + top`). */
        ds[1] = mk_disp_(2u, -1920, 0, 1920, 1080, -1920, 0, 1920, 1040, 1.0f, 1.0f, false);
        lnv_app_resolve_floating_placement_(lnv_rect(-4000.0f, -500.0f, 320.0f, 240.0f), 1.0f, 16384u,
                                            &b_win, ds, 2u, &pl);
        LNV_CHECK(pl.clamped_to_display);
        LNV_CHECK_EQ_INT(pl.desktop_x, -1912); /* -1920 + left(8) */
        LNV_CHECK_EQ_INT(pl.desktop_y, 30);    /* 0 + top(30) */
    }

    /* 4. Titlebar above client y=0:
     *    (a) No screen above -> titlebar [-top, 0) is off-screen, clamped down to `top` border
     *        (32 at 100%, 45 at 150% with 30 DIP titlebar, matching real Win32 150% measurements).
     *    (b) Screen above -> titlebar lands on upper screen so NOT clamped (desktop_y == 0),
     *        and target display is the lower screen (largest full-window intersection area, scale 1.0). */
    {
        LnvDisplayInfoEx d100 = mk_disp_(1u, 0, 0, 1920, 1080, 0, 0, 1920, 1040, 1.0f, 1.0f, true);
        LnvDisplayInfoEx d150 = mk_disp_(1u, 0, 0, 2880, 1620, 0, 0, 2880, 1560, 1.5f, 1.5f, true);
        LnvDisplayInfoEx stacked[2];

        lnv_app_resolve_floating_placement_(lnv_rect(100.0f, 0.0f, 400.0f, 300.0f), 1.0f, 16384u,
                                            &b_default, &d100, 1u, &pl);
        LNV_CHECK(pl.clamped_to_display);
        LNV_CHECK_EQ_INT(pl.desktop_x, 100);
        LNV_CHECK_EQ_INT(pl.desktop_y, 32);

        lnv_app_resolve_floating_placement_(lnv_rect(100.0f, 0.0f, 400.0f, 300.0f), 1.5f, 16384u,
                                            &b_win, &d150, 1u, &pl);
        LNV_CHECK(pl.clamped_to_display);
        LNV_CHECK_EQ_INT(pl.desktop_x, 100);
        LNV_CHECK_EQ_INT(pl.desktop_y, 45); /* round(30.0 * 1.5) */

        stacked[0] = d100;
        stacked[1] = mk_disp_(2u, 0, -1080, 1920, 1080, 0, -1080, 1920, 1080, 1.25f, 1.25f, false);
        lnv_app_resolve_floating_placement_(lnv_rect(100.0f, 0.0f, 400.0f, 300.0f), 1.25f, 16384u,
                                            &b_default, stacked, 2u, &pl);
        LNV_CHECK(!pl.clamped_to_display);
        LNV_CHECK_EQ_INT(pl.desktop_x, 100);
        LNV_CHECK_EQ_INT(pl.desktop_y, 0);
        LNV_CHECK(fabsf(pl.target_content_scale - 1.0f) < 1e-4f);
    }

    /* 5. Window straddling two monitors [0, 1920) and [1920, 3840) keeps its exact position. */
    {
        LnvDisplayInfoEx ds[2];
        ds[0] = mk_disp_(1u, 0, 0, 1920, 1080, 0, 0, 1920, 1040, 1.0f, 1.0f, true);
        ds[1] = mk_disp_(2u, 1920, 0, 1920, 1080, 1920, 0, 1920, 1040, 1.0f, 1.0f, false);
        lnv_app_resolve_floating_placement_(lnv_rect(1800.0f, 120.0f, 400.0f, 300.0f), 1.0f, 16384u,
                                            &b_default, ds, 2u, &pl);
        LNV_CHECK_EQ_INT(pl.desktop_x, 1800);
        LNV_CHECK_EQ_INT(pl.desktop_y, 120);
        LNV_CHECK(!pl.clamped_to_display);
    }

    /* 6. Display scale changed from 100% to 150% between save and reload: desktop x/y & DIP w/h preserved,
     *    and ultrawide width respects GPU max_texture_2d / 1.5f. */
    {
        LnvDisplayInfoEx d150 = mk_disp_(1u, 0, 0, 2880, 1620, 0, 0, 2880, 1560, 1.5f, 1.5f, true);
        lnv_app_resolve_floating_placement_(lnv_rect(300.0f, 180.0f, 500.0f, 320.0f), 1.0f, 16384u,
                                            &b_win, &d150, 1u, &pl);
        LNV_CHECK_EQ_INT(pl.desktop_x, 300);
        LNV_CHECK_EQ_INT(pl.desktop_y, 180);
        LNV_CHECK_EQ_INT(pl.width_dip, 500);
        LNV_CHECK_EQ_INT(pl.height_dip, 320);
        LNV_CHECK(!pl.clamped_to_display);
        LNV_CHECK(fabsf(pl.target_content_scale - 1.5f) < 1e-4f);

        lnv_app_resolve_floating_placement_(lnv_rect(100.0f, 100.0f, 12000.0f, 1200.0f), 1.0f, 16384u,
                                            &b_win, &d150, 1u, &pl);
        LNV_CHECK_EQ_INT(pl.width_dip, 10922); /* floor(16384 / 1.5) */
        LNV_CHECK_EQ_INT(pl.height_dip, 1200);
    }
}

typedef struct FakeFloatApplyState_ {
    int32_t cur_x;
    int32_t cur_y;
    int32_t cur_w;
    int32_t cur_h;
    int set_pos_calls;
    int get_pos_calls;
    int set_size_calls;
    int32_t first_move_dy; /* simulates Win32 WM_DPICHANGED +31 px drift on 100% -> 200% */
    bool stubborn_wm;      /* always ignores requested position (stays +10 px off) */
} FakeFloatApplyState_;

static LnvResult fake_float_set_pos_(void *user, int32_t x, int32_t y)
{
    FakeFloatApplyState_ *s = (FakeFloatApplyState_ *)user;
    s->set_pos_calls++;
    if (s->stubborn_wm) {
        s->cur_x = x;
        s->cur_y = y + 10;
    } else if (s->set_pos_calls == 1 && s->first_move_dy != 0) {
        s->cur_x = x;
        s->cur_y = y + s->first_move_dy;
    } else {
        s->cur_x = x;
        s->cur_y = y;
    }
    return LNV_OK;
}

static LnvResult fake_float_get_pos_(void *user, int32_t *out_x, int32_t *out_y)
{
    FakeFloatApplyState_ *s = (FakeFloatApplyState_ *)user;
    s->get_pos_calls++;
    *out_x = s->cur_x;
    *out_y = s->cur_y;
    return LNV_OK;
}

static LnvResult fake_float_set_size_(void *user, int32_t w_dip, int32_t h_dip)
{
    FakeFloatApplyState_ *s = (FakeFloatApplyState_ *)user;
    s->set_size_calls++;
    s->cur_w = w_dip;
    s->cur_h = h_dip;
    return LNV_OK;
}

/* Regression for PR #318 review round 3 (KI-403):
 * Cross-DPI move (100% -> 200%) triggers WM_DPICHANGED frame-height expansion (+31 px client drift)
 * without pumping platform events; lnv_app_apply_floating_geometry_ must resize based on
 * target_scale != created_scale, read back position, correct drift to exact requested coordinates,
 * and bound retries to at most 2 corrections if a WM refuses to move to exact coordinates. */
static void test_floating_apply_geometry_dpi_drift_and_retry(void)
{
    static const LnvAppFloatingApplyOps_ ops = {
        fake_float_set_pos_,
        fake_float_get_pos_,
        fake_float_set_size_
    };
    FakeFloatApplyState_ st;

    /* 1. 100% -> 200% move lands +31 px too low on 1st set_position; resize runs and 1st correction lands exact. */
    memset(&st, 0, sizeof(st));
    st.first_move_dy = 31;
    lnv_app_apply_floating_geometry_(&ops, &st, 2400, 200, 400, 300, 400, 300, 1.0f, 2.0f);
    LNV_CHECK_EQ_INT(st.cur_x, 2400);
    LNV_CHECK_EQ_INT(st.cur_y, 200);
    LNV_CHECK_EQ_INT(st.cur_w, 400);
    LNV_CHECK_EQ_INT(st.cur_h, 300);
    LNV_CHECK_EQ_INT(st.set_size_calls, 1);
    LNV_CHECK_EQ_INT(st.set_pos_calls, 2); /* initial move + 1 readback correction */
    LNV_CHECK_EQ_INT(st.get_pos_calls, 2); /* sees drift, then verifies exact match */

    /* 2. Stubborn WM always leaves window +10 px off -> stops after at most 2 correction retries (no infinite loop). */
    memset(&st, 0, sizeof(st));
    st.stubborn_wm = true;
    lnv_app_apply_floating_geometry_(&ops, &st, 100, 100, 320, 240, 320, 240, 1.0f, 1.0f);
    LNV_CHECK_EQ_INT(st.set_size_calls, 0); /* same scale and same size */
    LNV_CHECK_EQ_INT(st.set_pos_calls, 3);  /* 1 initial + 2 retries max */
    LNV_CHECK_EQ_INT(st.get_pos_calls, 2);
}

/* PR C (34#8): max_dip clamping must run before off-screen max_x/max_y clamping. */
static void test_floating_placement_oversized_clamp(void)
{
    LnvAppFloatingPlacement_ pl;
    const LnvAppWindowBordersDip_ b_win = {30.0f, 8.0f, 8.0f, 8.0f};
    LnvDisplayInfoEx d = mk_disp_(1u, 0, 0, 3840, 2160, 0, 0, 3840, 2160, 2.0f, 1.0f, true);

    /* max_texture_2d=4096 at content_scale=2.0 -> max_dip=2048; coord_scale=1.0 -> w_desk=2048. */
    lnv_app_resolve_floating_placement_(lnv_rect(5000.0f, 100.0f, 3000.0f, 500.0f), 1.0f, 4096u,
                                        &b_win, &d, 1u, &pl);
    LNV_CHECK(pl.clamped_to_display);
    LNV_CHECK_EQ_INT(pl.width_dip, 2048);
    LNV_CHECK_EQ_INT(pl.desktop_x, 1784); /* 3840 - 2048 - 8 */

    /* Oversized beyond monitor dimensions must align to right/bottom edge, not jump to min_x/min_y. */
    lnv_app_resolve_floating_placement_(lnv_rect(5000.0f, 5000.0f, 4500.0f, 3000.0f), 1.0f, 4096u,
                                        &b_win, &d, 1u, &pl);
    LNV_CHECK(pl.clamped_to_display);
    LNV_CHECK_EQ_INT(pl.width_dip, 2048);
    LNV_CHECK_EQ_INT(pl.height_dip, 2048);
    LNV_CHECK_EQ_INT(pl.desktop_x, 1784); /* 3840 - 2048 - 8 */
    LNV_CHECK_EQ_INT(pl.desktop_y, 104);  /* 2160 - 2048 - 8 */
}

/* 39#25: failed lnv_platform_window_hide / show in LnvApp must not mutate visible / hidden_with_owner / dirty. */
typedef struct AppShowFailState_ {
    const LnvPlatformBackendIface *orig_be;
    LnvPlatformWindow *fail_hide_pw;
    LnvPlatformWindow *fail_show_pw;
} AppShowFailState_;

static AppShowFailState_ *g_app_show_fail_ = NULL;

static LnvResult app_mock_window_show_(LnvPlatform *p, LnvPlatformWindow *w, bool show)
{
    AppShowFailState_ *st = g_app_show_fail_;
    if (st != NULL) {
        if (!show && w == st->fail_hide_pw) {
            return lnv_platform_fail_(p, LNV_ERR_IO, "injected window_hide failure");
        }
        if (show && w == st->fail_show_pw) {
            return lnv_platform_fail_(p, LNV_ERR_IO, "injected window_show failure");
        }
    }
    return st->orig_be->window_show(p, w, show);
}

static void test_dock_space_floating_hide_show_failure(void)
{
    LnvTrackingAllocator tr;
    AppFx f;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *wa = NULL, *wb = NULL;
    LnvPlatform *plat = NULL;
    LnvPlatformWindow *pw_a = NULL, *pw_fl = NULL;
    LnvPlatformBackendIface mock_be;
    AppShowFailState_ st;
    LnvUi *uia = NULL;
    LnvNode dock = {0u}, p1 = {0u}, p2 = {0u};
    LnvDockPanelDesc pd;
    uint32_t id_a = 0u, id_b = 0u, id_fl = 0u;
    uint32_t fa_before, ffl_before, fb_before;
    uint32_t fa_after, ffl_after;
    bool quit = false;
    LnvEvent ev;

    if (!fx_init_tracked_(&f, &tr, "conformance.app.floating_hide_show_failure_state")) return;

    wd.title = "Lunivect Owner Fail";
    wd.width = 400;
    wd.height = 280;
    wd.frame_mode = LNV_FRAME_CONTINUOUS;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &wa) == LNV_OK && wa != NULL);
    id_a = lnv_window_id(wa);
    uia = lnv_window_ui(wa);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
        uia, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

    wd.title = "Lunivect Sibling Fail";
    wd.width = 320;
    wd.height = 240;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &wb) == LNV_OK && wb != NULL);
    id_b = lnv_window_id(wb);

    LNV_REQUIRE(lnv_node_create(uia, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(uia, lnv_ui_root(uia), dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(uia, LNV_WIDGET_PANEL, &p1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(uia, LNV_WIDGET_PANEL, &p2) == LNV_OK);
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "editor"; pd.content = p1;
    LNV_CHECK_OK(lnv_dock_space_add_panel(uia, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "inspector"; pd.content = p2;
    LNV_CHECK_OK(lnv_dock_space_add_panel(uia, dock, &pd, "editor", LNV_DOCK_DROP_RIGHT, 0.4f));
    LNV_CHECK_OK(lnv_dock_space_float_panel(uia, dock, "inspector", lnv_rect(60.0f, 60.0f, 260.0f, 180.0f)));
    poll_n(&f, 3);
    id_fl = find_floating_window_id_from_stats_(f.app, id_a, id_b);
    LNV_REQUIRE(id_fl != 0u);

    plat = lnv_app_platform(f.app);
    pw_a = lnv_window_platform(wa);
    pw_fl = lnv_platform_window_from_id(plat, id_fl);
    LNV_REQUIRE(pw_a != NULL && pw_fl != NULL);

    memset(&st, 0, sizeof(st));
    st.orig_be = plat->be;
    mock_be = *st.orig_be;
    mock_be.window_show = app_mock_window_show_;
    plat->be = &mock_be;
    g_app_show_fail_ = &st;

    /* 1. Close request on A when hide(A) fails: A and its floating window stay visible and render. */
    wd_step_("close request hide failure keeps A visible");
    st.fail_hide_pw = pw_a;
    fa_before = count_stats_for_window_(f.app, id_a);
    ffl_before = count_stats_for_window_(f.app, id_fl);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED;
    ev.window_id = id_a;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(!quit);
    poll_n(&f, 3);
    LNV_CHECK(count_stats_for_window_(f.app, id_a) > fa_before);
    LNV_CHECK(count_stats_for_window_(f.app, id_fl) > ffl_before);

    /* 2. Close request on A succeeds hiding A, fails hiding floating aux: A stops, aux keeps rendering. */
    wd_step_("hide_owner_floating failure keeps aux visible");
    st.fail_hide_pw = pw_fl;
    fa_before = count_stats_for_window_(f.app, id_a);
    ffl_before = count_stats_for_window_(f.app, id_fl);
    fb_before = count_stats_for_window_(f.app, id_b);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED;
    ev.window_id = id_a;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(!quit);
    poll_n(&f, 3);
    LNV_CHECK_EQ_U64(count_stats_for_window_(f.app, id_a), fa_before);
    LNV_CHECK(count_stats_for_window_(f.app, id_fl) > ffl_before);
    LNV_CHECK(count_stats_for_window_(f.app, id_b) > fb_before);

    /* 3. Hide both cleanly, then show(A) while show(aux) fails: A resumes, aux stays hidden and retryable. */
    wd_step_("restore_owner_floating failure keeps aux hidden until retry");
    st.fail_hide_pw = NULL;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_HIDDEN;
    ev.window_id = id_a;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 2);
    ffl_before = count_stats_for_window_(f.app, id_fl);
    poll_n(&f, 2);
    LNV_CHECK_EQ_U64(count_stats_for_window_(f.app, id_fl), ffl_before);

    st.fail_show_pw = pw_fl;
    fa_before = count_stats_for_window_(f.app, id_a);
    LNV_CHECK_OK(lnv_platform_window_show(pw_a));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_SHOWN;
    ev.window_id = id_a;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 3);
    fa_after = count_stats_for_window_(f.app, id_a);
    ffl_after = count_stats_for_window_(f.app, id_fl);
    LNV_CHECK(fa_after > fa_before);
    LNV_CHECK_EQ_U64(ffl_after, ffl_before);

    /* Retry with show(aux) succeeding: aux must still have hidden_with_owner == true and resume now. */
    st.fail_show_pw = NULL;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_SHOWN;
    ev.window_id = id_a;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    poll_n(&f, 3);
    LNV_CHECK(count_stats_for_window_(f.app, id_fl) > ffl_after);

    plat->be = st.orig_be;
    g_app_show_fail_ = NULL;
    lnv_window_destroy(wa);
    lnv_window_destroy(wb);
    wd_step_("fx_destroy_tracked");
    fx_destroy_tracked_(&f, &tr);
}

/* Lock RFC-0026 §6.1 numerical equality between Platform locale directions and Text directions. */
#if defined(__cplusplus)
static_assert(LNV_LOCALE_DIRECTION_AUTO == LNV_TEXT_DIRECTION_AUTO, "locale/text AUTO mismatch");
static_assert(LNV_LOCALE_DIRECTION_LTR == LNV_TEXT_DIRECTION_LTR, "locale/text LTR mismatch");
static_assert(LNV_LOCALE_DIRECTION_RTL == LNV_TEXT_DIRECTION_RTL, "locale/text RTL mismatch");
#else
_Static_assert(LNV_LOCALE_DIRECTION_AUTO == LNV_TEXT_DIRECTION_AUTO, "locale/text AUTO mismatch");
_Static_assert(LNV_LOCALE_DIRECTION_LTR == LNV_TEXT_DIRECTION_LTR, "locale/text LTR mismatch");
_Static_assert(LNV_LOCALE_DIRECTION_RTL == LNV_TEXT_DIRECTION_RTL, "locale/text RTL mismatch");
#endif

static const char *g_app_mock_locale_ = NULL;

static LnvResult app_mock_preferred_locales_(LnvPlatform *p, LnvStrBuf *out, uint32_t *out_count)
{
    LNV_UNUSED(p);
    if (g_app_mock_locale_ == NULL) return LNV_ERR_UNSUPPORTED;
    {
        size_t n = strlen(g_app_mock_locale_) + 1u;
        if (lnv_strbuf_append(out, lnv_str_make(g_app_mock_locale_, n)) != LNV_OK) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        if (out_count != NULL) *out_count = 1u;
        return LNV_OK;
    }
}

static void test_follow_system_rtl_and_locale_changed(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    AppFx f;
    LnvWindow *win = NULL;
    LnvPlatform *plat = NULL;
    LnvPlatformBackendIface mock_be;
    const LnvPlatformBackendIface *orig_be = NULL;
    LnvUi *ui = NULL;
    LnvValue v;
    LnvEvent ev;
    bool quit = false;

    /* 1. Default prefs_flags == 0: opt-in RTL mirroring stays off even on RTL locale. */
    memset(&f, 0, sizeof(f));
    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &f.ctx) == LNV_OK);
    ad.app_name = "app.follow_system_rtl";
    if (lnv_app_create(f.ctx, &ad, &f.app) != LNV_OK) {
        if (env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
            printf("  SKIP: %s\n", lnv_context_last_error(f.ctx));
            lnv_context_destroy(f.ctx);
            lnv_tracking_allocator_destroy(&tr);
            return;
        }
        LNV_REQUIRE(false);
    }
    plat = lnv_app_platform(f.app);
    orig_be = plat->be;
    mock_be = *orig_be;
    mock_be.preferred_locales = app_mock_preferred_locales_;
    plat->be = &mock_be;
    g_app_mock_locale_ = "ar-EG";

    wd.title = "RTL Default Off";
    wd.width = 240;
    wd.height = 180;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &win) == LNV_OK);
    ui = lnv_window_ui(win);
    LNV_CHECK_OK(lnv_node_get(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, &v));
    LNV_CHECK_EQ_U64(v.u.bits, 0u);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_LOCALE_CHANGED;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK_OK(lnv_node_get(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, &v));
    LNV_CHECK_EQ_U64(v.u.bits, 0u);
    plat->be = orig_be;
    lnv_window_destroy(win);
    lnv_app_destroy(f.app);
    lnv_context_destroy(f.ctx);

    /* 2. With LNV_APP_PREFS_FOLLOW_SYSTEM_RTL: window creation and LOCALE_CHANGED mirror root. */
    memset(&f, 0, sizeof(f));
    LNV_REQUIRE(lnv_context_create(&cd, &f.ctx) == LNV_OK);
    ad = lnv_app_desc_default();
    ad.app_name = "app.follow_system_rtl_on";
    ad.prefs_flags = LNV_APP_PREFS_FOLLOW_SYSTEM_RTL;
    LNV_REQUIRE(lnv_app_create(f.ctx, &ad, &f.app) == LNV_OK);
    plat = lnv_app_platform(f.app);
    orig_be = plat->be;
    mock_be = *orig_be;
    mock_be.preferred_locales = app_mock_preferred_locales_;
    plat->be = &mock_be;
    g_app_mock_locale_ = "ar-EG";

    wd = lnv_window_desc_default();
    wd.title = "RTL Follow On";
    wd.width = 240;
    wd.height = 180;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &win) == LNV_OK);
    ui = lnv_window_ui(win);
    LNV_CHECK_OK(lnv_node_get(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, &v));
    LNV_CHECK_EQ_U64(v.u.bits, LNV_LOCALE_DIRECTION_RTL);

    g_app_mock_locale_ = "ar-Latn";
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_LOCALE_CHANGED;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK_OK(lnv_node_get(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, &v));
    LNV_CHECK_EQ_U64(v.u.bits, LNV_LOCALE_DIRECTION_LTR);

    g_app_mock_locale_ = "he-IL";
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK_OK(lnv_node_get(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, &v));
    LNV_CHECK_EQ_U64(v.u.bits, LNV_LOCALE_DIRECTION_RTL);

    plat->be = orig_be;
    g_app_mock_locale_ = NULL;
    lnv_window_destroy(win);
    lnv_app_destroy(f.app);
    lnv_context_destroy(f.ctx);
    {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&tr, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

static LnvSystemPrefs g_app_mock_prefs_;
static LnvResult g_app_mock_prefs_rc_ = LNV_OK;

static LnvResult app_mock_system_prefs_(LnvPlatform *p, LnvSystemPrefs *out_prefs)
{
    LNV_UNUSED(p);
    if (g_app_mock_prefs_rc_ != LNV_OK) return g_app_mock_prefs_rc_;
    *out_prefs = g_app_mock_prefs_;
    return LNV_OK;
}

extern LnvTheme *lnv_ui_effective_theme_(const LnvUi *ui, LnvNode node);

static LnvColor8 app_theme_color_(const LnvTheme *th, const char *name)
{
    LnvValue v;
    if (th != NULL && lnv_theme_token(th, name, &v) == LNV_OK && v.type == LNV_VALUE_COLOR) {
        return v.u.color;
    }
    return lnv_color8(0u, 0u, 0u, 0u);
}

static bool app_color_eq_(LnvColor8 a, LnvColor8 b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

/* An application that keeps its glass, whatever the system says. */
static bool app_keep_glass_event_(void *user, LnvApp *app, const LnvEvent *ev)
{
    LnvUi *const *ui = (LnvUi *const *)user;
    LNV_UNUSED(app);
    if (ev->type == LNV_EVENT_SYSTEM_PREFS_CHANGED && *ui != NULL) (void)lnv_ui_set_reduced_transparency(*ui, false);
    return false;
}

static void test_system_prefs_auto_follow_and_opt_out(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad;
    LnvWindowDesc wd;
    AppFx f;
    LnvWindow *win = NULL;
    LnvPlatform *plat = NULL;
    LnvPlatformBackendIface mock_be;
    const LnvPlatformBackendIface *orig_be = NULL;
    LnvUi *ui = NULL;
    LnvUi *keep_glass_ui = NULL;
    LnvTheme *hc_ref = NULL;
    LnvTheme *dark_ref = NULL;
    LnvTheme *light_ref = NULL;
    LnvTheme *custom_theme = NULL;
    LnvThemeToken custom_tok;
    LnvThemeDesc td;
    LnvColor8 custom_bg = lnv_color8(12u, 34u, 56u, 255u);
    LnvColor8 sys_accent = lnv_color8(233u, 55u, 99u, 255u);
    LnvColor8 explicit_accent = lnv_color8(44u, 188u, 77u, 255u);
    LnvEvent ev;
    bool quit = false;
    LnvAllocStats st;

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_SYSTEM_PREFS_CHANGED;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;

    /* 1. Default prefs_flags == 0: high contrast & reduced motion ON; accent OFF. */
    memset(&f, 0, sizeof(f));
    LNV_REQUIRE(lnv_context_create(&cd, &f.ctx) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_HIGH_CONTRAST, NULL, &hc_ref) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_DARK, NULL, &dark_ref) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &light_ref) == LNV_OK);

    ad = lnv_app_desc_default();
    ad.app_name = "app.system_prefs.default";
    if (lnv_app_create(f.ctx, &ad, &f.app) != LNV_OK) {
        if (env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
            printf("  SKIP: %s\n", lnv_context_last_error(f.ctx));
            lnv_theme_release(hc_ref);
            lnv_theme_release(dark_ref);
            lnv_theme_release(light_ref);
            lnv_context_destroy(f.ctx);
            lnv_tracking_allocator_destroy(&tr);
            return;
        }
        LNV_REQUIRE(false);
    }
    plat = lnv_app_platform(f.app);
    orig_be = plat->be;
    mock_be = *orig_be;
    mock_be.system_prefs = app_mock_system_prefs_;
    plat->be = &mock_be;

    g_app_mock_prefs_rc_ = LNV_OK;
    g_app_mock_prefs_ = lnv_system_prefs_default();
    g_app_mock_prefs_.theme = LNV_THEME_LIGHT;
    g_app_mock_prefs_.known_mask = LNV_SYS_PREF_HIGH_CONTRAST_KNOWN |
                                   LNV_SYS_PREF_REDUCED_MOTION_KNOWN |
                                   LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN |
                                   LNV_SYS_PREF_ACCENT_COLOR_KNOWN;
    g_app_mock_prefs_.high_contrast = true;
    g_app_mock_prefs_.reduced_motion = true;
    g_app_mock_prefs_.reduced_transparency = true;
    g_app_mock_prefs_.accent_color = sys_accent;
    g_app_mock_prefs_.font_scale = 1.25f;
    g_app_mock_prefs_.known_mask |= LNV_SYS_PREF_FONT_SCALE_KNOWN;

    wd = lnv_window_desc_default();
    wd.title = "SysPrefs Default";
    wd.width = 240;
    wd.height = 180;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &win) == LNV_OK);
    ui = lnv_window_ui(win);
    LNV_CHECK(app_color_eq_(app_theme_color_(lnv_ui_effective_theme_(ui, lnv_ui_root(ui)), "window.background"),
                            app_theme_color_(hc_ref, "window.background")));
    LNV_CHECK(lnv_anim_driver_reduced_motion(lnv_ui_anim_driver(ui)));
    LNV_CHECK(lnv_ui_reduced_transparency(ui));
    LNV_CHECK_NEAR(lnv_ui_font_scale(ui), 1.25f, 0.0f);
    LNV_CHECK(!app_color_eq_(app_theme_color_(lnv_ui_effective_theme_(ui, lnv_ui_root(ui)), "color.accent"),
                             sys_accent));

    /* Dynamic change: turn off high contrast & reduced motion, switch to Dark. */
    g_app_mock_prefs_.high_contrast = false;
    g_app_mock_prefs_.reduced_motion = false;
    g_app_mock_prefs_.reduced_transparency = false;
    g_app_mock_prefs_.font_scale = 2.0f;
    g_app_mock_prefs_.theme = LNV_THEME_DARK;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(app_color_eq_(app_theme_color_(lnv_ui_effective_theme_(ui, lnv_ui_root(ui)), "window.background"),
                            app_theme_color_(dark_ref, "window.background")));
    LNV_CHECK(!lnv_anim_driver_reduced_motion(lnv_ui_anim_driver(ui)));
    LNV_CHECK(!lnv_ui_reduced_transparency(ui));
    LNV_CHECK_NEAR(lnv_ui_font_scale(ui), 2.0f, 0.0f);

    /* A system that cannot tell leaves alone what the application has set. */
    g_app_mock_prefs_.known_mask &= ~(uint32_t)LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN;
    LNV_CHECK_OK(lnv_ui_set_reduced_transparency(ui, true));
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(lnv_ui_reduced_transparency(ui));
    g_app_mock_prefs_.known_mask |= LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN;

    plat->be = orig_be;
    lnv_window_destroy(win);
    lnv_app_destroy(f.app);
    lnv_theme_release(hc_ref);
    lnv_theme_release(dark_ref);
    lnv_theme_release(light_ref);
    lnv_context_destroy(f.ctx);

    /* 2. Opt-out high contrast & reduced motion + opt-in system accent (when theme_options.accent.a == 0). */
    memset(&f, 0, sizeof(f));
    LNV_REQUIRE(lnv_context_create(&cd, &f.ctx) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &light_ref) == LNV_OK);
    ad = lnv_app_desc_default();
    ad.app_name = "app.system_prefs.flags";
    ad.callbacks.user = &keep_glass_ui;
    ad.callbacks.event = app_keep_glass_event_;
    ad.prefs_flags = LNV_APP_PREFS_NO_AUTO_HIGH_CONTRAST |
                     LNV_APP_PREFS_NO_AUTO_REDUCED_MOTION |
                     LNV_APP_PREFS_NO_AUTO_FONT_SCALE |
                     LNV_APP_PREFS_FOLLOW_SYSTEM_ACCENT;
    LNV_REQUIRE(lnv_app_create(f.ctx, &ad, &f.app) == LNV_OK);
    plat = lnv_app_platform(f.app);
    orig_be = plat->be;
    mock_be = *orig_be;
    mock_be.system_prefs = app_mock_system_prefs_;
    plat->be = &mock_be;
    g_app_mock_prefs_.theme = LNV_THEME_LIGHT;
    g_app_mock_prefs_.high_contrast = true;
    g_app_mock_prefs_.reduced_motion = true;
    g_app_mock_prefs_.reduced_transparency = true;
    g_app_mock_prefs_.accent_color = sys_accent;

    wd = lnv_window_desc_default();
    wd.title = "SysPrefs Flags";
    wd.width = 240;
    wd.height = 180;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &win) == LNV_OK);
    ui = lnv_window_ui(win);
    LNV_CHECK(app_color_eq_(app_theme_color_(lnv_ui_effective_theme_(ui, lnv_ui_root(ui)), "window.background"),
                            app_theme_color_(light_ref, "window.background")));
    LNV_CHECK(!lnv_anim_driver_reduced_motion(lnv_ui_anim_driver(ui)));
    LNV_CHECK_NEAR(lnv_ui_font_scale(ui), 1.0f, 0.0f);
    LNV_CHECK(lnv_ui_reduced_transparency(ui));   /* no flag keeps it off; the application does (RFC-0029 §6.4.8) */
    LNV_CHECK_OK(lnv_ui_set_reduced_transparency(ui, false));
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(lnv_ui_reduced_transparency(ui));   /* the system again */
    keep_glass_ui = ui;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(!lnv_ui_reduced_transparency(ui));
    keep_glass_ui = NULL;
    LNV_CHECK(app_color_eq_(app_theme_color_(lnv_ui_effective_theme_(ui, lnv_ui_root(ui)), "color.accent"),
                            sys_accent));

    plat->be = orig_be;
    lnv_window_destroy(win);
    lnv_app_destroy(f.app);
    lnv_theme_release(light_ref);
    lnv_context_destroy(f.ctx);

    /* 3. Explicit theme_options.accent wins over FOLLOW_SYSTEM_ACCENT. */
    memset(&f, 0, sizeof(f));
    LNV_REQUIRE(lnv_context_create(&cd, &f.ctx) == LNV_OK);
    LnvBuiltinThemeOptions explicit_opts = lnv_builtin_theme_options_default();
    ad = lnv_app_desc_default();
    ad.app_name = "app.system_prefs.explicit_accent";
    ad.prefs_flags = LNV_APP_PREFS_FOLLOW_SYSTEM_ACCENT | LNV_APP_PREFS_NO_AUTO_HIGH_CONTRAST;
    explicit_opts.accent = explicit_accent;
    ad.theme_options = &explicit_opts;
    LNV_REQUIRE(lnv_app_create(f.ctx, &ad, &f.app) == LNV_OK);
    plat = lnv_app_platform(f.app);
    orig_be = plat->be;
    mock_be = *orig_be;
    mock_be.system_prefs = app_mock_system_prefs_;
    plat->be = &mock_be;
    g_app_mock_prefs_.theme = LNV_THEME_LIGHT;
    g_app_mock_prefs_.accent_color = sys_accent;

    wd = lnv_window_desc_default();
    wd.title = "SysPrefs Explicit Accent";
    wd.width = 240;
    wd.height = 180;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &win) == LNV_OK);
    ui = lnv_window_ui(win);
    LNV_CHECK(app_color_eq_(app_theme_color_(lnv_ui_effective_theme_(ui, lnv_ui_root(ui)), "color.accent"),
                            explicit_accent));

    plat->be = orig_be;
    lnv_window_destroy(win);
    lnv_app_destroy(f.app);
    lnv_context_destroy(f.ctx);

    /* 4. Explicit user_theme stays untouched on high contrast, while reduced_motion still follows. */
    memset(&f, 0, sizeof(f));
    LNV_REQUIRE(lnv_context_create(&cd, &f.ctx) == LNV_OK);
    memset(&custom_tok, 0, sizeof(custom_tok));
    custom_tok.name = "window.background";
    custom_tok.value.type = LNV_VALUE_COLOR;
    custom_tok.value.u.color = custom_bg;
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.tokens = &custom_tok;
    td.token_count = 1u;
    LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &custom_theme) == LNV_OK);

    ad = lnv_app_desc_default();
    ad.app_name = "app.system_prefs.user_theme";
    ad.theme = custom_theme;
    LNV_REQUIRE(lnv_app_create(f.ctx, &ad, &f.app) == LNV_OK);
    plat = lnv_app_platform(f.app);
    orig_be = plat->be;
    mock_be = *orig_be;
    mock_be.system_prefs = app_mock_system_prefs_;
    plat->be = &mock_be;
    g_app_mock_prefs_.high_contrast = true;
    g_app_mock_prefs_.reduced_motion = true;

    wd = lnv_window_desc_default();
    wd.title = "SysPrefs User Theme";
    wd.width = 240;
    wd.height = 180;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &win) == LNV_OK);
    ui = lnv_window_ui(win);
    LNV_CHECK(app_color_eq_(app_theme_color_(lnv_ui_effective_theme_(ui, lnv_ui_root(ui)), "window.background"),
                            custom_bg));
    LNV_CHECK(lnv_anim_driver_reduced_motion(lnv_ui_anim_driver(ui)));

    g_app_mock_prefs_.reduced_motion = false;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(app_color_eq_(app_theme_color_(lnv_ui_effective_theme_(ui, lnv_ui_root(ui)), "window.background"),
                            custom_bg));
    LNV_CHECK(!lnv_anim_driver_reduced_motion(lnv_ui_anim_driver(ui)));

    plat->be = orig_be;
    lnv_window_destroy(win);
    lnv_app_destroy(f.app);
    lnv_theme_release(custom_theme);
    lnv_context_destroy(f.ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* ==== T7-AND-01 Part 2b: Back gesture ownership lock (RFC-0025 §6) =========================== */

typedef struct BackTestState_ {
    uint32_t intercept_calls;
    bool last_intercept;
    uint32_t minimize_calls;
    uint32_t app_back_events;
    uint32_t popup_closed_count;
    bool consume_commit;
} BackTestState_;

static BackTestState_ g_back_test_;
static const LnvPlatformBackendIface *g_back_orig_be_ = NULL;

static void back_popup_closed_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    BackTestState_ *s = (BackTestState_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    s->popup_closed_count++;
}

static void back_mock_caps_ex_(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    if (g_back_orig_be_->caps_ex != NULL) g_back_orig_be_->caps_ex(p, out);
    out->back_intercept = true;
}

static LnvResult back_mock_set_intercept_(LnvPlatform *p, LnvPlatformWindow *w, bool intercept)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    g_back_test_.intercept_calls++;
    g_back_test_.last_intercept = intercept;
    return LNV_OK;
}

static LnvResult back_mock_minimize_(LnvPlatform *p, LnvPlatformWindow *w)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    g_back_test_.minimize_calls++;
    return LNV_OK;
}

static bool back_app_ev_cb_(void *user, LnvApp *app, const LnvEvent *ev)
{
    BackTestState_ *s = (BackTestState_ *)user;
    LNV_UNUSED(app);
    if (ev->type == LNV_EVENT_BACK_REQUESTED) {
        s->app_back_events++;
        if (ev->u.back.phase == LNV_BACK_COMMIT && s->consume_commit) return true;
    }
    return false;
}

static void push_back_ev_(LnvPlatform *plat, uint32_t wid, LnvBackPhase phase, float progress)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_BACK_REQUESTED;
    ev.window_id = wid;
    ev.u.back.phase = phase;
    ev.u.back.edge = LNV_BACK_EDGE_LEFT;
    ev.u.back.progress = progress;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
}

static void test_mobile_back_routing_ownership_lock(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvPlatform *plat;
    LnvPlatformBackendIface mock_be;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *win = NULL;
    LnvUi *ui = NULL;
    LnvNode pop = {0u};
    LnvPopupDesc pd = lnv_popup_desc_default();
    uint32_t wid;
    bool quit = false;

    memset(&g_back_test_, 0, sizeof(g_back_test_));
    lnv_tracking_allocator_init(&tr, NULL);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    ad.app_name = "conformance.app.mobile_back_routing_ownership_lock";
    ad.callbacks.event = back_app_ev_cb_;
    ad.callbacks.user = &g_back_test_;
    if (lnv_app_create(ctx, &ad, &app) != LNV_OK) {
        printf("  skipping mobile_back_routing_ownership_lock: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
        return;
    }
    plat = lnv_app_platform(app);
    g_back_orig_be_ = plat->be;
    mock_be = *g_back_orig_be_;
    mock_be.caps_ex = back_mock_caps_ex_;
    mock_be.window_set_back_intercept = back_mock_set_intercept_;
    mock_be.window_minimize = back_mock_minimize_;
    plat->be = &mock_be;

    wd.width = 320;
    wd.height = 480;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);
    wid = lnv_window_id(win);
    ui = lnv_window_ui(win);
    LNV_CHECK_OK(lnv_app_poll(app, &quit));
    LNV_CHECK_EQ_U64(g_back_test_.intercept_calls, 0u);

    /* 1. App back stack enables intercept. */
    LNV_CHECK_OK(lnv_app_set_has_back_stack(app, true));
    LNV_CHECK(g_back_test_.last_intercept);
    LNV_CHECK_EQ_U64(g_back_test_.intercept_calls, 1u);

    /* 2. Gesture starts with open popup -> UI owns ALL phases; app sees 0 events; COMMIT closes popup. */
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &pop) == LNV_OK);
    LNV_CHECK_OK(lnv_node_on(ui, pop, LNV_UI_EVENT_POPUP_CLOSED, 0u, back_popup_closed_cb_, &g_back_test_, NULL));
    pd.content = pop;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    push_back_ev_(plat, wid, LNV_BACK_PREDICTIVE_START, 0.0f);
    push_back_ev_(plat, wid, LNV_BACK_PREDICTIVE_PROGRESS, 0.5f);
    push_back_ev_(plat, wid, LNV_BACK_COMMIT, 1.0f);
    LNV_CHECK_OK(lnv_app_poll(app, &quit));
    LNV_CHECK_EQ_U64(g_back_test_.app_back_events, 0u);
    LNV_CHECK_EQ_U64(g_back_test_.popup_closed_count, 1u);
    LNV_CHECK_EQ_U64(g_back_test_.minimize_calls, 0u);

    /* 3. Gesture starts with NO popup -> app receives ALL phases; consumed COMMIT does not minimize. */
    g_back_test_.consume_commit = true;
    push_back_ev_(plat, wid, LNV_BACK_PREDICTIVE_START, 0.0f);
    push_back_ev_(plat, wid, LNV_BACK_PREDICTIVE_PROGRESS, 0.4f);
    push_back_ev_(plat, wid, LNV_BACK_COMMIT, 1.0f);
    LNV_CHECK_OK(lnv_app_poll(app, &quit));
    LNV_CHECK_EQ_U64(g_back_test_.app_back_events, 3u);
    LNV_CHECK_EQ_U64(g_back_test_.minimize_calls, 0u);

    /* 4. Unconsumed COMMIT invokes window_minimize (Android moveTaskToBack) without quitting. */
    g_back_test_.consume_commit = false;
    push_back_ev_(plat, wid, LNV_BACK_COMMIT, 0.0f);
    LNV_CHECK_OK(lnv_app_poll(app, &quit));
    LNV_CHECK_EQ_U64(g_back_test_.app_back_events, 4u);
    LNV_CHECK_EQ_U64(g_back_test_.minimize_calls, 1u);
    LNV_CHECK(!quit);

    /* Clearing back stack disables intercept. */
    LNV_CHECK_OK(lnv_app_set_has_back_stack(app, false));
    LNV_CHECK(!g_back_test_.last_intercept);

    plat->be = g_back_orig_be_;
    lnv_node_destroy(ui, pop);
    lnv_window_destroy(win);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static uint32_t g_popup_caps_ex_calls_;
static const LnvPlatformBackendIface *g_popup_caps_orig_be_;

static void popup_count_caps_ex_(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    g_popup_caps_ex_calls_++;
    if (g_popup_caps_orig_be_->caps_ex != NULL) g_popup_caps_orig_be_->caps_ex(p, out);
    out->back_intercept = false;
}

/* Desktop platforms without back_intercept must not query caps_ex every frame while a popup is open. */
static void test_popup_no_per_frame_caps_ex(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvPlatform *plat;
    LnvPlatformBackendIface mock_be;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *win = NULL;
    LnvUi *ui = NULL;
    LnvNode pop = {0u};
    LnvPopupDesc pd = lnv_popup_desc_default();
    bool quit = false;
    uint32_t before, i;

    lnv_tracking_allocator_init(&tr, NULL);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    ad.app_name = "conformance.app.popup_no_per_frame_caps_ex";
    if (lnv_app_create(ctx, &ad, &app) != LNV_OK) {
        printf("  skipping popup_no_per_frame_caps_ex: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
        return;
    }
    plat = lnv_app_platform(app);
    g_popup_caps_orig_be_ = plat->be;
    mock_be = *g_popup_caps_orig_be_;
    mock_be.caps_ex = popup_count_caps_ex_;
    plat->be = &mock_be;

    wd.width = 320;
    wd.height = 240;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);
    ui = lnv_window_ui(win);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &pop) == LNV_OK);
    LNV_CHECK_OK(lnv_app_poll(app, &quit));

    g_popup_caps_ex_calls_ = 0u;
    before = g_popup_caps_ex_calls_;
    pd.content = pop;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    for (i = 0u; i < 10u; ++i) {
        lnv_window_request_frame(win);
        LNV_CHECK_OK(lnv_app_poll(app, &quit));
    }
    LNV_CHECK(g_popup_caps_ex_calls_ - before <= 1u);

    plat->be = g_popup_caps_orig_be_;
    lnv_node_destroy(ui, pop);
    lnv_window_destroy(win);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static LnvResult drag_btn_mock_start_(void *user, uint32_t window_id, const LnvDragDesc *desc, uint64_t drag_id)
{
    LNV_UNUSED(user); LNV_UNUSED(window_id); LNV_UNUSED(desc); LNV_UNUSED(drag_id);
    return LNV_OK;
}

static void drag_btn_on_click_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    uint32_t *clicks = (uint32_t *)user;
    LNV_UNUSED(ui); LNV_UNUSED(ev);
    (*clicks)++;
}

static void test_drag_start_cancels_button_press(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformHostServices hs;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *plat = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformWindow *pw = NULL;
    LnvUi *ui = NULL;
    LnvNode root, btn;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvDragDesc dd = lnv_drag_desc_default();
    LnvEvent ev;
    uint32_t wid = 0u;
    uint32_t clicks = 0u;
    uint64_t drag_id = 0ull;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    hs = lnv_platform_host_services_init();
    hs.start_drag = drag_btn_mock_start_;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &plat) == LNV_OK);
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)1u;
    wd.width = 400;
    wd.height = 300;
    LNV_REQUIRE(lnv_platform_window_create(plat, &wd, &pw) == LNV_OK);
    wid = lnv_platform_window_id(pw);

    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_button(ui) == LNV_OK);
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, root, btn));
    LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_CLICK, 0u, drag_btn_on_click_, &clicks, NULL));

    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* Press the button and verify PRESSED state is active. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.window_id = wid;
    ev.timestamp_ns = 20 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1ull;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    ev.u.pointer.x = 60.0f;
    ev.u.pointer.y = 20.0f;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    while (lnv_platform_poll_event(plat, &ev)) LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    fi.time_ns = 24 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_PRESSED) != 0u);
    LNV_CHECK_EQ_U64(clicks, 0u);

    /* Start outgoing OS drag, then push two stale releases (simulating SDL + OS synthesis). */
    dd.text_utf8 = "item";
    LNV_CHECK_OK(lnv_platform_start_drag(plat, pw, &dd, &drag_id));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.window_id = wid;
    ev.timestamp_ns = 30 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1ull;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = 60.0f;
    ev.u.pointer.y = 20.0f;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    while (lnv_platform_poll_event(plat, &ev)) LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    fi.time_ns = 34 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* Button must be released visually and MUST NOT fire a bogus click. */
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_PRESSED) == 0u);
    LNV_CHECK_EQ_U64(clicks, 0u);

    /* Next real press + release clicks normally. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.window_id = wid;
    ev.timestamp_ns = 40 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_id = 1ull;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    ev.u.pointer.x = 60.0f;
    ev.u.pointer.y = 20.0f;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.timestamp_ns = 45 * LNV_NS_PER_MS;
    ev.u.pointer.buttons = 0u;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    while (lnv_platform_poll_event(plat, &ev)) LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    fi.time_ns = 50 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(clicks, 1u);
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_PRESSED) == 0u);

    lnv_ui_destroy(ui);
    lnv_platform_window_destroy(pw);
    lnv_platform_destroy(plat);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

typedef struct AppMenuRouteProbe_ {
    uint32_t close_requests;
    uint32_t about_events;
    uint32_t n1_keys;
    uint32_t n2_keys;
    LnvKey last_n1_key;
    LnvKeyMods last_n1_mods;
} AppMenuRouteProbe_;

static LnvResult app_mock_set_app_menu_(LnvPlatform *p, const LnvAppMenuItem *top_menus, uint32_t count,
                                        const LnvAppMenuMirror_ *new_mirror, uint64_t next_epoch)
{
    LNV_UNUSED(p);
    LNV_UNUSED(top_menus);
    LNV_UNUSED(count);
    LNV_UNUSED(new_mirror);
    LNV_UNUSED(next_epoch);
    return LNV_OK;
}

static LnvResult app_mock_set_app_menu_state_(LnvPlatform *p, uint32_t item_id, bool enabled, bool checked)
{
    LNV_UNUSED(p);
    LNV_UNUSED(item_id);
    LNV_UNUSED(enabled);
    LNV_UNUSED(checked);
    return LNV_OK;
}

static bool app_menu_probe_event_(void *user, LnvApp *app, const LnvEvent *ev)
{
    AppMenuRouteProbe_ *pr = (AppMenuRouteProbe_ *)user;
    LNV_UNUSED(app);
    if (ev->type == LNV_EVENT_WINDOW_CLOSE_REQUESTED) {
        pr->close_requests++;
        return true; /* veto close so window stays alive for checks */
    }
    if (ev->type == LNV_EVENT_APP_MENU_ACTIVATED && ev->u.app_menu.role == LNV_APP_MENU_ROLE_ABOUT) {
        pr->about_events++;
        return true;
    }
    return false;
}

static void app_menu_n1_key_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    AppMenuRouteProbe_ *pr = (AppMenuRouteProbe_ *)user;
    LNV_UNUSED(ui);
    if (ev->type == LNV_UI_EVENT_KEY_DOWN && ev->input != NULL) {
        pr->n1_keys++;
        pr->last_n1_key = ev->input->u.key.key;
        pr->last_n1_mods = ev->input->u.key.mods;
        ev->handled = true;
    }
}

static void app_menu_n2_key_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    AppMenuRouteProbe_ *pr = (AppMenuRouteProbe_ *)user;
    LNV_UNUSED(ui);
    if (ev->type == LNV_UI_EVENT_KEY_DOWN && ev->input != NULL) {
        pr->n2_keys++;
        ev->handled = true;
    }
}

static void test_app_menu_focus_scoped_routing(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvContextDesc cd = lnv_context_desc_default();
    AppFx f;
    LnvAppDesc ad;
    LnvWindowDesc wd;
    LnvWindow *w1 = NULL, *w2 = NULL;
    LnvPlatform *plat;
    const LnvPlatformBackendIface *orig_be;
    LnvPlatformBackendIface mock_be;
    LnvAppMenuItem items[4];
    LnvAppMenuItem top;
    AppMenuRouteProbe_ pr;
    LnvUi *ui1;
    LnvNode root1, n1 = {0u}, n2 = {0u};
    LnvEvent ev;
    uint64_t ep = 0u, gen_before = 0u, gen_after = 0u;
    uint32_t w1id, w2id;
    bool quit = false;
    LnvKeyMods expected_primary =
#if defined(__APPLE__)
        LNV_MOD_SUPER;
#else
        LNV_MOD_CTRL;
#endif

    memset(&pr, 0, sizeof(pr));
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    memset(&f, 0, sizeof(f));
    LNV_REQUIRE(lnv_context_create(&cd, &f.ctx) == LNV_OK);
    ad = lnv_app_desc_default();
    ad.app_name = "app.menu.routing";
    ad.callbacks.event = app_menu_probe_event_;
    ad.callbacks.user = &pr;
    LNV_REQUIRE(lnv_app_create(f.ctx, &ad, &f.app) == LNV_OK);
    plat = lnv_app_platform(f.app);
    orig_be = plat->be;
    mock_be = *orig_be;
    mock_be.set_app_menu = app_mock_set_app_menu_;
    mock_be.set_app_menu_item_state = app_mock_set_app_menu_state_;
    plat->be = &mock_be;

    memset(items, 0, sizeof(items));
    items[0].item_id = 1u;
    items[0].kind = LNV_APP_MENU_ITEM_ACTION;
    items[0].role = LNV_APP_MENU_ROLE_COPY;
    items[0].label_utf8 = "Copy";
    items[0].enabled = true;
    items[1].item_id = 2u;
    items[1].kind = LNV_APP_MENU_ITEM_ACTION;
    items[1].role = LNV_APP_MENU_ROLE_CLOSE_WINDOW;
    items[1].label_utf8 = "Close";
    items[1].enabled = true;
    items[2].item_id = 3u;
    items[2].kind = LNV_APP_MENU_ITEM_ACTION;
    items[2].role = LNV_APP_MENU_ROLE_ABOUT;
    items[2].label_utf8 = "About";
    items[2].enabled = true;
    items[3].item_id = 4u;
    items[3].kind = LNV_APP_MENU_ITEM_ACTION;
    items[3].role = LNV_APP_MENU_ROLE_QUIT;
    items[3].label_utf8 = "Quit";
    items[3].enabled = true;
    memset(&top, 0, sizeof(top));
    top.kind = LNV_APP_MENU_ITEM_SUBMENU;
    top.label_utf8 = "App";
    top.enabled = true;
    top.submenu_items = items;
    top.submenu_count = 4u;
    LNV_CHECK_OK(lnv_platform_set_app_menu(plat, &top, 1u, &ep));
    LNV_CHECK_EQ_U64(ep, 1u);

    wd = lnv_window_desc_default();
    wd.title = "W1";
    wd.width = 240;
    wd.height = 180;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &w1) == LNV_OK);
    wd.title = "W2";
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &w2) == LNV_OK);
    w1id = lnv_window_id(w1);
    w2id = lnv_window_id(w2);
    ui1 = lnv_window_ui(w1);
    root1 = lnv_ui_root(ui1);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui1, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui1, LNV_WIDGET_BUTTON, &n1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui1, LNV_WIDGET_BUTTON, &n2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui1, root1, n1));
    LNV_CHECK_OK(lnv_node_append(ui1, root1, n2));
    LNV_CHECK_OK(lnv_node_on(ui1, n1, LNV_UI_EVENT_KEY_DOWN, 0u, app_menu_n1_key_, &pr, NULL));
    LNV_CHECK_OK(lnv_node_on(ui1, n2, LNV_UI_EVENT_KEY_DOWN, 0u, app_menu_n2_key_, &pr, NULL));

    /* Settle initial OS focus events, then focus w1 and node n1; sync state through poll. */
    poll_n(&f, 3);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_FOCUS_GAINED;
    ev.window_id = w1id;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK_OK(lnv_node_focus(ui1, n1, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK_EQ_U64(lnv_platform_focused_window_id_(plat), w1id);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui1).id, n1.id);

    /* 1. Valid COPY routes to focused n1 with primary mod + 'c'. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_APP_MENU_ACTIVATED;
    ev.u.app_menu.menu_epoch = ep;
    ev.u.app_menu.item_id = 1u;
    ev.u.app_menu.role = LNV_APP_MENU_ROLE_COPY;
    ev.u.app_menu.target_window_id = w1id;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK_EQ_U64(pr.n1_keys, 1u);
    LNV_CHECK_EQ_U64(pr.last_n1_key, (LnvKey)'c');
    LNV_CHECK_EQ_U64(pr.last_n1_mods, expected_primary);

    /* 2. Stale CLOSE_WINDOW across w1 -> w2 -> w1 switch must be dropped. */
    gen_before = lnv_platform_window_focus_edit_gen_(lnv_platform_window_from_id(plat, w1id));
    {
        LnvEvent fe;
        memset(&fe, 0, sizeof(fe));
        fe.type = LNV_EVENT_WINDOW_FOCUS_LOST;
        fe.window_id = w1id;
        LNV_CHECK_OK(lnv_platform_push_event(plat, &fe));
        fe.type = LNV_EVENT_WINDOW_FOCUS_GAINED;
        fe.window_id = w2id;
        LNV_CHECK_OK(lnv_platform_push_event(plat, &fe));
        fe.type = LNV_EVENT_WINDOW_FOCUS_LOST;
        fe.window_id = w2id;
        LNV_CHECK_OK(lnv_platform_push_event(plat, &fe));
        fe.type = LNV_EVENT_WINDOW_FOCUS_GAINED;
        fe.window_id = w1id;
        LNV_CHECK_OK(lnv_platform_push_event(plat, &fe));
    }
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    gen_after = lnv_platform_window_focus_edit_gen_(lnv_platform_window_from_id(plat, w1id));
    LNV_CHECK(gen_after > gen_before);
    ev.u.app_menu.item_id = 2u;
    ev.u.app_menu.role = LNV_APP_MENU_ROLE_CLOSE_WINDOW;
    ev.u.app_menu.target_window_id = w1id;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    lnv_platform_window_bump_focus_edit_gen_(lnv_platform_window_from_id(plat, w1id));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK_EQ_U64(pr.close_requests, 0u);

    /* 3. Stale COPY across intra-window focus change n1 -> n2 before delivery must be dropped. */
    ev.u.app_menu.item_id = 1u;
    ev.u.app_menu.role = LNV_APP_MENU_ROLE_COPY;
    ev.u.app_menu.target_window_id = w1id;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_node_focus(ui1, n2, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK_EQ_U64(pr.n1_keys, 1u);
    LNV_CHECK_EQ_U64(pr.n2_keys, 0u);

    /* 4. Global ABOUT with target_window_id == 0 still delivers; destroyed target window COPY drops safely;
     *    unhandled QUIT requests exit. */
    lnv_window_destroy(w2);
    w2 = NULL;
    ev.u.app_menu.item_id = 1u;
    ev.u.app_menu.role = LNV_APP_MENU_ROLE_COPY;
    ev.u.app_menu.target_window_id = w2id;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev.u.app_menu.item_id = 3u;
    ev.u.app_menu.role = LNV_APP_MENU_ROLE_ABOUT;
    ev.u.app_menu.target_window_id = 0u;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    ev.u.app_menu.item_id = 4u;
    ev.u.app_menu.role = LNV_APP_MENU_ROLE_QUIT;
    LNV_CHECK_OK(lnv_platform_push_event(plat, &ev));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK_EQ_U64(pr.about_events, 1u);
    LNV_CHECK_EQ_U64(pr.n1_keys, 1u);
    LNV_CHECK_EQ_U64(pr.n2_keys, 0u);
    LNV_CHECK(quit);

    plat->be = orig_be;
    lnv_window_destroy(w1);
    lnv_app_destroy(f.app);
    lnv_context_destroy(f.ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

typedef struct AppStartupLogCap_ {
    uint32_t error_count;
    bool expect_error;
} AppStartupLogCap_;

static void app_startup_log_write_(void *user, const LnvLogRecord *record)
{
    AppStartupLogCap_ *cap = (AppStartupLogCap_ *)user;
    if (cap == NULL || record == NULL) return;
    if (record->level >= LNV_LOG_ERROR) {
        cap->error_count++;
        if (!cap->expect_error) {
            fprintf(stderr, "  unexpected [error] %s: %s\n",
                    record->module != NULL ? record->module : "",
                    record->message != NULL ? record->message : "");
        }
    }
}

static void test_startup_no_error_logs(void)
{
    AppStartupLogCap_ cap;
    LnvLogSink sink;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc d = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvWindow *win = NULL;
    bool quit = false;
    LnvResult r;

    memset(&cap, 0, sizeof(cap));
    memset(&sink, 0, sizeof(sink));
    sink.size = (uint32_t)sizeof(sink);
    sink.min_level = LNV_LOG_DEBUG;
    sink.write = app_startup_log_write_;
    sink.user = &cap;
    cd.log = &sink;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

#if !defined(__APPLE__)
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    d.app_name = "Lunivect startup log test";
    d.gpu = &gd;
    d.callbacks.frame = null_frame;
    r = lnv_app_create(ctx, &d, &app);
    if (r == LNV_ERR_UNSUPPORTED && env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
        printf("  SKIP: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }
    LNV_REQUIRE(r == LNV_OK);

    wd.title = "Startup log test";
    wd.width = 240;
    wd.height = 160;
    LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);
    LNV_CHECK_OK(lnv_app_poll(app, &quit));
    LNV_CHECK_EQ_U64(cap.error_count, 0u);

    /* Direct public lnv_platform_native_display call must preserve last_error + ERROR log on unsupported drivers. */
    {
        LnvNativeSurface ds;
        uint32_t after_direct_errors;
        LnvResult ndr;
        cap.expect_error = true;
        ndr = lnv_platform_native_display(lnv_app_platform(app), &ds);
        cap.expect_error = false;
        if (ndr == LNV_ERR_UNSUPPORTED) {
            LNV_CHECK(lnv_context_last_error(ctx)[0] != '\0');
            LNV_CHECK(cap.error_count >= 1u);
        } else {
            LNV_CHECK_EQ_INT((int)ndr, (int)LNV_OK);
        }
        after_direct_errors = cap.error_count;
        lnv_window_destroy(win);
        lnv_app_destroy(app);
        LNV_CHECK_EQ_U64(cap.error_count, after_direct_errors);
    }

    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct RetireAckSpy_ {
    uint32_t surf_acks;
    uint32_t bg_acks;
    uint32_t surf_acks_in_frame;
    bool saw_sc_alive_on_ack;
    bool saw_target_sc_alive_on_ack;
    LnvApp *obs_app;
    bool in_frame_cb;
    bool fire_in_frame;
    bool fired_in_frame;
    bool destroy_win_on_surf_event;
    bool destroy_win_on_focus_event;
    bool fired_destroy_win;
    bool fail_create_in_frame;
    bool consume_terminating;
    uint32_t terminating_seen;
    int64_t fail_after_alloc;
    uint32_t expected_fail_wid;
    LnvResult fail_create_rc;
    LnvTrackingAllocator *tr;
    LnvWindow *target_win;
} RetireAckSpy_;

static RetireAckSpy_ g_retire_ack_spy_;

static void retire_ack_observer_(uint32_t event_type, bool any_sc_alive)
{
    if (any_sc_alive) g_retire_ack_spy_.saw_sc_alive_on_ack = true;
    if (event_type == LNV_EVENT_SURFACE_DESTROYED && g_retire_ack_spy_.obs_app != NULL &&
        g_retire_ack_spy_.expected_fail_wid != 0u &&
        lnv_app_swapchain_alive_for_test_(g_retire_ack_spy_.obs_app, g_retire_ack_spy_.expected_fail_wid)) {
        g_retire_ack_spy_.saw_target_sc_alive_on_ack = true;
    }
    if (event_type == LNV_EVENT_SURFACE_DESTROYED) {
        g_retire_ack_spy_.surf_acks++;
        if (g_retire_ack_spy_.in_frame_cb) g_retire_ack_spy_.surf_acks_in_frame++;
    }
    if (event_type == LNV_EVENT_DID_ENTER_BACKGROUND) g_retire_ack_spy_.bg_acks++;
}

static bool retire_ack_event_cb_(void *user, LnvApp *app, const LnvEvent *ev)
{
    LNV_UNUSED(user);
    LNV_UNUSED(app);
    if (ev->type == LNV_EVENT_TERMINATING) {
        g_retire_ack_spy_.terminating_seen++;
        return g_retire_ack_spy_.consume_terminating;
    }
    if (((ev->type == LNV_EVENT_SURFACE_DESTROYED && g_retire_ack_spy_.destroy_win_on_surf_event) ||
         (ev->type == LNV_EVENT_WINDOW_FOCUS_GAINED && g_retire_ack_spy_.destroy_win_on_focus_event)) &&
        !g_retire_ack_spy_.fired_destroy_win &&
        g_retire_ack_spy_.target_win != NULL) {
        g_retire_ack_spy_.fired_destroy_win = true;
        lnv_window_destroy(g_retire_ack_spy_.target_win);
        g_retire_ack_spy_.target_win = NULL;
    }
    return false;
}

static bool retire_ack_frame_cb_(void *user, LnvApp *app, const LnvAppFrame *fi)
{
    LNV_UNUSED(user);
    LNV_UNUSED(fi);
    g_retire_ack_spy_.in_frame_cb = true;
    if (g_retire_ack_spy_.fail_create_in_frame && !g_retire_ack_spy_.fired_in_frame &&
        g_retire_ack_spy_.tr != NULL) {
        LnvWindow *w_fail = NULL;
        LnvEvent ev;
        g_retire_ack_spy_.fired_in_frame = true;
        g_retire_ack_spy_.fail_create_rc =
            create_window_failing_after_(app, g_retire_ack_spy_.tr, true,
                                         g_retire_ack_spy_.fail_after_alloc, &w_fail);
        if (g_retire_ack_spy_.fail_create_rc == LNV_OK && w_fail != NULL) {
            lnv_window_destroy(w_fail);
        } else {
            memset(&ev, 0, sizeof(ev));
            ev.window_id = g_retire_ack_spy_.expected_fail_wid;
            ev.type = LNV_EVENT_SURFACE_DESTROYED;
            lnv_app_dispatch_event_for_test_(app, &ev);
        }
    } else if (g_retire_ack_spy_.fire_in_frame && !g_retire_ack_spy_.fired_in_frame &&
               g_retire_ack_spy_.target_win != NULL) {
        LnvEvent ev;
        g_retire_ack_spy_.fired_in_frame = true;
        memset(&ev, 0, sizeof(ev));
        ev.window_id = lnv_window_id(g_retire_ack_spy_.target_win);
        ev.type = LNV_EVENT_SURFACE_DESTROYED;
        lnv_app_dispatch_event_for_test_(app, &ev);

        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_DID_ENTER_BACKGROUND;
        lnv_app_dispatch_event_for_test_(app, &ev);
    }
    g_retire_ack_spy_.in_frame_cb = false;
    return false;
}

static void test_deferred_swapchain_retire_acks_after_destroy(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc d = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvWindow *win = NULL;
    bool quit = false;
    LnvResult r;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
#if !defined(__APPLE__)
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    d.app_name = "Lunivect deferred retire ack test";
    d.gpu = &gd;
    d.callbacks.event = retire_ack_event_cb_;
    d.callbacks.frame = retire_ack_frame_cb_;
    r = lnv_app_create(ctx, &d, &app);
    if (r == LNV_ERR_UNSUPPORTED && env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
        printf("  SKIP: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }
    LNV_REQUIRE(r == LNV_OK);

    /* Scenario 1: real in-frame SURFACE_DESTROYED + DID_ENTER_BACKGROUND (no window destroy). */
    wd.title = "Deferred retire ack 1";
    wd.width = 240;
    wd.height = 160;
    LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);
    memset(&g_retire_ack_spy_, 0, sizeof(g_retire_ack_spy_));
    g_retire_ack_spy_.target_win = win;
    g_retire_ack_spy_.fire_in_frame = true;
    lnv_app_set_ack_sync_observer_for_test_(retire_ack_observer_);
    LNV_CHECK_OK(lnv_app_poll(app, &quit)); /* triggers real frame callback -> dispatches inside lnv_app_render_ */
    lnv_app_set_ack_sync_observer_for_test_(NULL);
    LNV_CHECK(g_retire_ack_spy_.fired_in_frame);
    LNV_CHECK_EQ_U64(g_retire_ack_spy_.surf_acks_in_frame, 0u);
    LNV_CHECK_EQ_U64(g_retire_ack_spy_.surf_acks, 1u);
    LNV_CHECK_EQ_U64(g_retire_ack_spy_.bg_acks, 1u);
    LNV_CHECK(!g_retire_ack_spy_.saw_sc_alive_on_ack);
    lnv_window_destroy(win);
    win = NULL;
    LNV_CHECK_OK(lnv_app_poll(app, &quit));

    /* Scenario 2: callback destroys window (marking dead with sc alive), then SURFACE_DESTROYED arrives before reap. */
    wd.title = "Deferred retire ack 2";
    LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);
    memset(&g_retire_ack_spy_, 0, sizeof(g_retire_ack_spy_));
    lnv_app_set_ack_sync_observer_for_test_(retire_ack_observer_);
    LNV_CHECK_OK(lnv_app_poll(app, &quit)); /* ensures w->sc is created */
    {
        uint32_t wid = lnv_window_id(win);
        LnvEvent ev;
        g_retire_ack_spy_.target_win = win;
        g_retire_ack_spy_.destroy_win_on_focus_event = true;
        memset(&ev, 0, sizeof(ev));
        ev.window_id = wid;
        ev.type = LNV_EVENT_WINDOW_FOCUS_GAINED;
        lnv_app_dispatch_event_for_test_(app, &ev); /* marks win->dead = true, leaves sc alive */
        win = NULL;
        LNV_CHECK(g_retire_ack_spy_.fired_destroy_win);
        memset(&ev, 0, sizeof(ev));
        ev.window_id = wid;
        ev.type = LNV_EVENT_SURFACE_DESTROYED;
        lnv_app_dispatch_event_for_test_(app, &ev);
    }
    lnv_app_set_ack_sync_observer_for_test_(NULL);
    LNV_CHECK_EQ_U64(g_retire_ack_spy_.surf_acks, 1u);
    LNV_CHECK(!g_retire_ack_spy_.saw_sc_alive_on_ack);
    LNV_CHECK_OK(lnv_app_poll(app, &quit));

    /* Scenario 3: real in-frame SURFACE_DESTROYED where event callback destroys window. */
    wd.title = "Deferred retire ack 3";
    LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);
    memset(&g_retire_ack_spy_, 0, sizeof(g_retire_ack_spy_));
    g_retire_ack_spy_.target_win = win;
    g_retire_ack_spy_.fire_in_frame = true;
    g_retire_ack_spy_.destroy_win_on_surf_event = true;
    lnv_app_set_ack_sync_observer_for_test_(retire_ack_observer_);
    LNV_CHECK_OK(lnv_app_poll(app, &quit));
    lnv_app_set_ack_sync_observer_for_test_(NULL);
    LNV_CHECK(g_retire_ack_spy_.fired_in_frame);
    LNV_CHECK(g_retire_ack_spy_.fired_destroy_win);
    LNV_CHECK_EQ_U64(g_retire_ack_spy_.surf_acks_in_frame, 0u);
    LNV_CHECK_EQ_U64(g_retire_ack_spy_.surf_acks, 1u);
    LNV_CHECK_EQ_U64(g_retire_ack_spy_.bg_acks, 1u);
    LNV_CHECK(!g_retire_ack_spy_.saw_sc_alive_on_ack);

    lnv_app_destroy(app);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* KI-1110: LNV_EVENT_TERMINATING must quit LnvApp whether or not event callback returns true. */
static void test_terminating_exits_loop(void)
{
    int consume;
    for (consume = 0; consume <= 1; ++consume) {
        LnvContextDesc cd = lnv_context_desc_default();
        LnvAppDesc d = lnv_app_desc_default();
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        LnvWindowDesc wd = lnv_window_desc_default();
        LnvContext *ctx = NULL;
        LnvApp *app = NULL;
        LnvWindow *win = NULL;
        LnvEvent ev;
        bool quit = false;
        LnvResult r;

        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
#if !defined(__APPLE__)
        gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
        d.app_name = "Lunivect terminating test";
        d.gpu = &gd;
        d.callbacks.event = retire_ack_event_cb_;
        d.callbacks.frame = retire_ack_frame_cb_;
        r = lnv_app_create(ctx, &d, &app);
        if (r == LNV_ERR_UNSUPPORTED && env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
            printf("  SKIP: %s\n", lnv_context_last_error(ctx));
            lnv_context_destroy(ctx);
            return;
        }
        LNV_REQUIRE(r == LNV_OK);
        wd.title = "Terminating";
        wd.width = 200;
        wd.height = 120;
        wd.frame_mode = LNV_FRAME_ON_DEMAND;
        LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);

        memset(&g_retire_ack_spy_, 0, sizeof(g_retire_ack_spy_));
        g_retire_ack_spy_.consume_terminating = (consume != 0);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TERMINATING;
        LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(app), &ev));
        LNV_CHECK_OK(lnv_app_poll(app, &quit));
        LNV_CHECK_EQ_U64(g_retire_ack_spy_.terminating_seen, 1u);
        LNV_CHECK(quit);
        lnv_window_destroy(win);
        lnv_app_destroy(app);

        /* Also confirm lnv_app_run exits immediately on a fresh app when TERMINATING arrives. */
        LNV_REQUIRE(lnv_app_create(ctx, &d, &app) == LNV_OK);
        LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);
        memset(&g_retire_ack_spy_, 0, sizeof(g_retire_ack_spy_));
        g_retire_ack_spy_.consume_terminating = (consume != 0);
        LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(app), &ev));
        LNV_CHECK_OK(lnv_app_run(app));
        LNV_CHECK_EQ_U64(g_retire_ack_spy_.terminating_seen, 1u);

        lnv_window_destroy(win);
        lnv_app_destroy(app);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

/* PR #401 follow-up #3: window created inside a callback that fails AFTER swapchain creation
 * must already carry its platform window id so SURFACE_DESTROYED defers ack until sc is retired. */
static void test_window_create_fail_after_sc_acks_safely(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc d = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvWindow *win = NULL;
    LnvWindow *probe = NULL;
    LnvAllocStats a, b;
    int64_t plain_allocs;
    uint32_t probe_wid;
    bool quit = false;
    LnvResult r;

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
#if !defined(__APPLE__)
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    d.app_name = "Lunivect fail-after-sc ack test";
    d.gpu = &gd;
    d.callbacks.event = retire_ack_event_cb_;
    d.callbacks.frame = retire_ack_frame_cb_;
    r = lnv_app_create(ctx, &d, &app);
    if (r == LNV_ERR_UNSUPPORTED && env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
        printf("  SKIP: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
        return;
    }
    LNV_REQUIRE(r == LNV_OK);

    wd.title = "Host win";
    wd.width = 200;
    wd.height = 140;
    wd.frame_mode = LNV_FRAME_CONTINUOUS;
    wd.ui = false;
    LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);
    /* Warm up UI subsystems so the failing create allocates right inside lnv_ui_create after sc. */
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(app, &wd, &probe) == LNV_OK);
    lnv_window_destroy(probe);
    probe = NULL;
    LNV_CHECK_OK(lnv_app_poll(app, &quit));

    /* Measure plain (window + swapchain) allocations and next platform window id. */
    lnv_tracking_allocator_stats(&tr, &a);
    LNV_REQUIRE(create_window_failing_after_(app, &tr, false, -1, &probe) == LNV_OK);
    probe_wid = lnv_window_id(probe);
    lnv_tracking_allocator_stats(&tr, &b);
    lnv_window_destroy(probe);
    probe = NULL;
    plain_allocs = (int64_t)(b.total_count - a.total_count);
    LNV_REQUIRE(plain_allocs > 0);

    memset(&g_retire_ack_spy_, 0, sizeof(g_retire_ack_spy_));
    g_retire_ack_spy_.obs_app = app;
    g_retire_ack_spy_.fail_create_in_frame = true;
    g_retire_ack_spy_.fail_after_alloc = plain_allocs;
    g_retire_ack_spy_.expected_fail_wid = probe_wid + 1u;
    g_retire_ack_spy_.tr = &tr;
    lnv_app_set_ack_sync_observer_for_test_(retire_ack_observer_);
    LNV_CHECK_OK(lnv_app_poll(app, &quit));
    lnv_app_set_ack_sync_observer_for_test_(NULL);

    LNV_CHECK(g_retire_ack_spy_.fired_in_frame);
    LNV_CHECK_EQ_INT(g_retire_ack_spy_.fail_create_rc, LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_EQ_U64(g_retire_ack_spy_.surf_acks_in_frame, 0u);
    LNV_CHECK_EQ_U64(g_retire_ack_spy_.surf_acks, 1u);
    LNV_CHECK(!g_retire_ack_spy_.saw_target_sc_alive_on_ack);

    lnv_window_destroy(win);
    lnv_app_destroy(app);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_app_single_instance_secondary_exits(void)
{
#if !defined(__ANDROID__) && !(defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)   /* there is only ever one */
    LnvContext *ctx = NULL;
    LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
    LnvSingleInstance *primary = NULL;
    bool is_primary = false;
    LnvAppDesc ad = lnv_app_desc_default();
    LnvApp *app = (LnvApp *)(uintptr_t)0x1u;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvEvent ev;
    char app_id[64];
    const char *args[2] = {"lnv-app-test.exe", "opened.flac"};
    bool got = false;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    snprintf(app_id, sizeof(app_id), "lnv.app.si.%llu.%lu",
             (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull),
             (unsigned long)(uintptr_t)&sd);
    sd.app_id = app_id;
    sd.forward_timeout_ms = 1000u;
    LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sd, &primary, &is_primary) == LNV_OK);
    LNV_REQUIRE(is_primary && primary != NULL);

    sd.argc = 2;
    sd.argv = args;
    sd.working_dir = "/music";
    ad.single_instance = &sd;
    LNV_CHECK_EQ_INT(lnv_app_create(ctx, &ad, &app), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(app == NULL);

    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_single_instance_attach_platform(primary, p));
    while (lnv_platform_poll_event(p, &ev)) {
        if (ev.type == LNV_EVENT_OPEN_FILES) {
            LNV_CHECK(ev.u.open_files.from_second_instance);
            LNV_CHECK_EQ_U64(ev.u.open_files.count, 1u);
            LNV_CHECK(strcmp(ev.u.open_files.paths[0], "opened.flac") == 0);
            LNV_CHECK(ev.u.open_files.working_dir != NULL &&
                      strcmp(ev.u.open_files.working_dir, "/music") == 0);
            got = true;
        }
    }
    LNV_CHECK(got);
    LNV_CHECK_OK(lnv_single_instance_attach_platform(primary, NULL));
    lnv_single_instance_destroy(primary);
    lnv_platform_destroy(p);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
#endif
}

static void test_app_theme_options_ptr_versioning(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvAppDesc ad;
    LnvApp *app = NULL;
    LnvBuiltinThemeOptions bad_opts;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* Smaller than v1 sizeof(LnvBuiltinThemeOptions) must fail cleanly without leaking. */
    memset(&bad_opts, 0, sizeof(bad_opts));
    bad_opts.size = 0u;
    ad = lnv_app_desc_default();
    ad.theme_options = &bad_opts;
    LNV_CHECK_EQ_INT(lnv_app_create(ctx, &ad, &app), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(app == NULL);

    bad_opts.size = (uint32_t)(sizeof(LnvBuiltinThemeOptions) - 1u);
    LNV_CHECK_EQ_INT(lnv_app_create(ctx, &ad, &app), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(app == NULL);

    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_conformance_app_theme_options_ptr_versioning(void)
{
    typedef struct GrownThemeOpts_ {
        LnvBuiltinThemeOptions base;
        uint64_t future_field;
    } GrownThemeOpts_;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvAppDesc ad;
    LnvApp *app = NULL;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *win = NULL;
    LnvUi *ui = NULL;
    LnvTheme *th = NULL;
    LnvValue v;
    LnvColor8 want_accent = lnv_color8(220u, 40u, 90u, 255u);
    GrownThemeOpts_ grown;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    memset(&grown, 0, sizeof(grown));
    grown.base = lnv_builtin_theme_options_default();
    grown.base.size = (uint32_t)sizeof(grown);
    grown.base.accent = want_accent;
    grown.base.density = LNV_DENSITY_COMPACT;
    grown.future_field = UINT64_C(0xCAFEBABE12345678);

    ad = lnv_app_desc_default();
    ad.app_name = "conformance.app.theme_options_ptr";
    ad.theme_options = &grown.base;
    if (lnv_app_create(ctx, &ad, &app) == LNV_OK) {
        wd.title = "theme-opts";
        wd.width = 160u;
        wd.height = 120u;
        wd.flags |= LNV_PLATFORM_WINDOW_HIDDEN;
        wd.ui = true;
        LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);
        ui = lnv_window_ui(win);
        LNV_REQUIRE(ui != NULL);
        th = lnv_ui_effective_theme_(ui, (LnvNode){0});
        LNV_REQUIRE(th != NULL);
        LNV_CHECK(app_color_eq_(app_theme_color_(th, "color.accent"), want_accent));
        LNV_CHECK_OK(lnv_theme_token(th, "control.height", &v));
        LNV_CHECK_EQ_U64(v.type, LNV_VALUE_LENGTH);
        LNV_CHECK_NEAR(v.u.length.value, 24.0f, 1e-3f);
        lnv_window_destroy(win);
        lnv_app_destroy(app);
    } else {
        fprintf(stderr, "skip conformance.app.theme_options_ptr_versioning (no display/GPU)\n");
    }

    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ---- Per-window frame rate cap tests (RFC-0033 §2.1, §3.1, §7) ------------------------------- */

static int64_t fcap_jitter_ns_(uint64_t *rng)
{
    /* Deterministic LCG producing [-1,000,000, +1,000,000] ns (±1 ms). */
    *rng = (*rng * 6364136223846793005ULL) + 1442695040888963407ULL;
    return (int64_t)(((*rng >> 32) % 2000001u)) - 1000000;
}

static void fcap_sim_fifo_(float display_hz, float target_fps, uint32_t target_frames,
                           int64_t min_vb, int64_t max_vb, double tol_fps)
{
    LnvAppFrameCapState_ st;
    uint64_t rng = 0x123456789ABCDEF0ULL;
    int64_t vb_ns = lnv_app_frame_cap_period_ns_(display_hz);
    int64_t vb = 0, last_vb = -1;
    uint32_t rendered = 0u;
    double elapsed_s, avg_fps;
    memset(&st, 0, sizeof(st));
    st.refresh_ns = vb_ns;
    st.period_ns = lnv_app_frame_cap_period_ns_(target_fps);

    while (rendered < target_frames) {
        int64_t now_ns = vb * vb_ns + fcap_jitter_ns_(&rng);
        int64_t wake_ns = 0, pred_ns = 0;
        if (now_ns < 0) now_ns = 0;
        if (lnv_app_frame_cap_check_(&st, true, now_ns, &wake_ns, &pred_ns)) {
            int64_t committed = lnv_app_frame_cap_commit_(&st, true, now_ns);
            LNV_CHECK(committed == pred_ns);
            if (last_vb >= 0) {
                int64_t dvb = vb - last_vb;
                LNV_CHECK(dvb >= min_vb && dvb <= max_vb);
            }
            last_vb = vb;
            rendered++;
        } else {
            LNV_CHECK(wake_ns > now_ns);
        }
        vb++;
        LNV_REQUIRE(vb < (int64_t)target_frames * 16);
    }
    elapsed_s = ((double)last_vb * (double)vb_ns) / 1e9;
    avg_fps = (double)(target_frames - 1u) / elapsed_s;
    printf("  fcap_fifo: %.0fHz -> %.0ffps frames=%u avg=%.3ffps\n",
           (double)display_hz, (double)target_fps, (unsigned)target_frames, avg_fps);
    LNV_CHECK(fabs(avg_fps - (double)target_fps) <= tol_fps);
}

static void fcap_sim_fifo_mismatch_(float real_hz, float reported_hz, LnvFrameRateCapMode mode,
                                    float target_fps, uint32_t target_frames, int64_t expected_dvb,
                                    bool with_jitter)
{
    LnvAppFrameCapState_ st;
    uint64_t rng = 0x51A7F00DCAFE1234ULL;
    int64_t real_vb_ns = lnv_app_frame_cap_period_ns_(real_hz);
    int64_t vb = 0, last_vb = -1;
    uint32_t rendered = 0u, dvb1 = 0u, dvb2 = 0u, other = 0u, bad = 0u;

    memset(&st, 0, sizeof(st));
    st.refresh_ns = lnv_app_frame_cap_period_ns_(reported_hz);
    st.period_ns = (mode == LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY)
                       ? st.refresh_ns
                       : lnv_app_frame_cap_period_ns_(target_fps);

    while (rendered < target_frames) {
        int64_t now_ns = vb * real_vb_ns + (with_jitter ? fcap_jitter_ns_(&rng) : 0);
        int64_t wake_ns = 0, pred_ns = 0;
        if (now_ns < 0) now_ns = 0;
        if (lnv_app_frame_cap_check_(&st, true, now_ns, &wake_ns, &pred_ns)) {
            int64_t committed = lnv_app_frame_cap_commit_(&st, true, now_ns);
            LNV_CHECK(committed == pred_ns);
            if (last_vb >= 0) {
                int64_t dvb = vb - last_vb;
                if (dvb == 1) dvb1++;
                else if (dvb == 2) dvb2++;
                else other++;
                if (dvb != expected_dvb) bad++;
            }
            last_vb = vb;
            rendered++;
        } else {
            LNV_CHECK(wake_ns > now_ns);
        }
        vb++;
        LNV_REQUIRE(vb < (int64_t)target_frames * 16);
    }
    printf("  fcap_mismatch(jit=%d): real=%.2f rep=%.2f mode=%u target=%.0f -> dvb1=%u dvb2=%u other=%u bad=%u\n",
           with_jitter ? 1 : 0, (double)real_hz, (double)reported_hz, (unsigned)mode,
           (double)target_fps, (unsigned)dvb1, (unsigned)dvb2, (unsigned)other, (unsigned)bad);
    LNV_CHECK_EQ_U64(bad, 0u);
}

static void test_frame_rate_cap_virtual_clock(void)
{
    LnvAppFrameCapState_ st;
    int64_t wake_ns = 0, pred_ns = 0, t = 0, prev_commit = -1;
    uint64_t rng = 0xCAFEBABE12345678ULL;
    uint32_t i;

    LNV_CHECK(!lnv_app_frame_cap_validate_(99u, 60.0f));
    LNV_CHECK(!lnv_app_frame_cap_validate_(LNV_FRAME_RATE_CAP_FIXED, 0.0f));
    LNV_CHECK(!lnv_app_frame_cap_validate_(LNV_FRAME_RATE_CAP_FIXED, 0.9f));
    LNV_CHECK(!lnv_app_frame_cap_validate_(LNV_FRAME_RATE_CAP_FIXED, 1000.1f));
    LNV_CHECK(!lnv_app_frame_cap_validate_(LNV_FRAME_RATE_CAP_FIXED, NAN));
    LNV_CHECK(!lnv_app_frame_cap_validate_(LNV_FRAME_RATE_CAP_FIXED, INFINITY));
    LNV_CHECK(!lnv_app_frame_cap_validate_(LNV_FRAME_RATE_CAP_FIXED, -INFINITY));
    LNV_CHECK(lnv_app_frame_cap_validate_(LNV_FRAME_RATE_CAP_NONE, -1.0f));
    LNV_CHECK(lnv_app_frame_cap_validate_(LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY, NAN));
    LNV_CHECK(lnv_app_frame_cap_validate_(LNV_FRAME_RATE_CAP_FIXED, 1.0f));
    LNV_CHECK(lnv_app_frame_cap_validate_(LNV_FRAME_RATE_CAP_FIXED, 1000.0f));

    /* FIFO virtual clock with ±1 ms jitter over 10,000 frames (RFC-0033 §7). */
    fcap_sim_fifo_(120.0f, 60.0f, 10000u, 2, 2, 0.05);
    fcap_sim_fifo_(120.0f, 30.0f, 10000u, 4, 4, 0.05);
    fcap_sim_fifo_(120.0f, 90.0f, 10000u, 1, 2, 0.20);
    fcap_sim_fifo_(144.0f, 60.0f, 10000u, 2, 3, 0.20);

    /* PR #413: reported vs real refresh mismatch + fractional NTSC rates (20,000 frames, no jitter & ±1 ms). */
    fcap_sim_fifo_mismatch_(60.00f, 59.94f, LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY, 0.0f, 20000u, 1, false);
    fcap_sim_fifo_mismatch_(120.00f, 119.88f, LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY, 0.0f, 20000u, 1, false);
    fcap_sim_fifo_mismatch_(119.88f, 119.88f, LNV_FRAME_RATE_CAP_FIXED, 60.0f, 20000u, 2, false);
    fcap_sim_fifo_mismatch_(59.94f, 59.94f, LNV_FRAME_RATE_CAP_FIXED, 30.0f, 20000u, 2, false);
    fcap_sim_fifo_mismatch_(60.00f, 59.94f, LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY, 0.0f, 20000u, 1, true);
    fcap_sim_fifo_mismatch_(120.00f, 119.88f, LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY, 0.0f, 20000u, 1, true);
    fcap_sim_fifo_mismatch_(119.88f, 119.88f, LNV_FRAME_RATE_CAP_FIXED, 60.0f, 20000u, 2, true);
    fcap_sim_fifo_mismatch_(59.94f, 59.94f, LNV_FRAME_RATE_CAP_FIXED, 30.0f, 20000u, 2, true);

    /* Non-FIFO (MAILBOX/IMMEDIATE) exact pacing over 10,000 frames with zero drift. */
    memset(&st, 0, sizeof(st));
    st.period_ns = lnv_app_frame_cap_period_ns_(60.0f);
    st.refresh_ns = lnv_app_frame_cap_period_ns_(120.0f);
    for (i = 0u; i < 10000u; ++i) {
        int64_t check_t = t + ((i > 0u) ? (fcap_jitter_ns_(&rng) / 2) : 0);
        if (check_t < 0) check_t = 0;
        if (!lnv_app_frame_cap_check_(&st, false, check_t, &wake_ns, &pred_ns)) {
            LNV_CHECK(wake_ns > check_t);
            check_t = wake_ns;
            LNV_REQUIRE(lnv_app_frame_cap_check_(&st, false, check_t, &wake_ns, &pred_ns));
        }
        prev_commit = lnv_app_frame_cap_commit_(&st, false, check_t);
        LNV_CHECK(prev_commit == (int64_t)i * st.period_ns);
        t = prev_commit + st.period_ns;
    }

    /* Stall > 1 full period re-anchors instead of emitting a catch-up burst. */
    {
        int64_t stall_t = prev_commit + st.period_ns * 5;
        int64_t r = lnv_app_frame_cap_commit_(&st, false, stall_t);
        LNV_CHECK(r == stall_t);
        LNV_CHECK(!lnv_app_frame_cap_check_(&st, false, stall_t + 1000, &wake_ns, NULL));
        LNV_CHECK(wake_ns == stall_t + st.period_ns);
    }
}

/* KI-1117: toggling a single 120 Hz FIFO window FIXED 60 -> NONE -> FIXED 60 must keep UI time_ns
 * monotonic and animation opacity non-decreasing with zero errors. */
static void test_frame_rate_cap_toggle_monotonic_ui_time(void)
{
    LnvContext *ctx = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode box = {0u};
    LnvValue target = lnv_value_float(1.0f);
    LnvUiFrameInfo fi;
    LnvAppFrameCapState_ cap;
    int64_t refresh_ns = lnv_app_frame_cap_period_ns_(120.0f);
    int64_t last_ui_ns = 0;
    int64_t t_seq[5];
    int i;
    float prev_op = -1.0f;

    memset(&cap, 0, sizeof(cap));
    cap.refresh_ns = refresh_ns;
    cap.period_ns = lnv_app_frame_cap_period_ns_(60.0f);

    /* Build realistic FIXED 60 -> NONE -> FIXED 60 sequence on 120 Hz FIFO:
     * frame 0 (FIXED 60 at t=0): target = 8.333 ms, next_target = 25.000 ms
     * frame 1 (FIXED 60 at t=12.500001 ms): pred = 20.833334 >= 20.833334 -> target = 25.000 ms (+4.167 ms ahead)
     * frame 2 (NONE at t=12.500002 ms): t + refresh_ns = 20.833335 ms (< 25.000 ms, raw regression!)
     * frame 3 (FIXED 60 at t=30.000 ms): pred = 38.333 ms >= 41.667 - 4.167 ms -> target = 41.667 ms
     * frame 4 (FIXED 60 at t=46.000 ms): pred = 54.333 ms -> target = 58.333 ms */
    LNV_REQUIRE(lnv_app_frame_cap_check_(&cap, true, 0, NULL, &t_seq[0]));
    (void)lnv_app_frame_cap_commit_(&cap, true, 0);
    LNV_REQUIRE(lnv_app_frame_cap_check_(&cap, true, 12500001, NULL, &t_seq[1]));
    (void)lnv_app_frame_cap_commit_(&cap, true, 12500001);
    t_seq[2] = 12500002 + refresh_ns; /* NONE path */
    LNV_CHECK(t_seq[2] < t_seq[1]);
    LNV_REQUIRE(lnv_app_frame_cap_check_(&cap, true, 30000000, NULL, &t_seq[3]));
    (void)lnv_app_frame_cap_commit_(&cap, true, 30000000);
    LNV_REQUIRE(lnv_app_frame_cap_check_(&cap, true, 46000000, NULL, &t_seq[4]));
    (void)lnv_app_frame_cap_commit_(&cap, true, 46000000);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, box, LNV_PROP_OPACITY, 0.0f));
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), box) == LNV_OK);

    memset(&fi, 0, sizeof(fi));
    fi.size = (uint32_t)sizeof(fi);
    fi.width = 200.0f;
    fi.height = 100.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = lnv_app_clamp_ui_time_ns_(&last_ui_ns, t_seq[0]);
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_animate_to(ui, box, LNV_PROP_OPACITY, &target,
                                      100 * LNV_NS_PER_MS, lnv_easing_preset(LNV_EASE_LINEAR), NULL));

    for (i = 1; i < 5; ++i) {
        float op;
        int64_t clamped = lnv_app_clamp_ui_time_ns_(&last_ui_ns, t_seq[i]);
        fi.time_ns = clamped;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        op = lnv_node_get_float(ui, box, LNV_PROP_OPACITY);
        LNV_CHECK(op >= prev_op - 1e-6f);
        prev_op = op;
    }
    printf("  toggle_monotonic_ui_time: raw_back=%lldns final_op=%.3f\n",
           (long long)(t_seq[2] - t_seq[1]), (double)prev_op);
    LNV_CHECK(prev_op > 0.2f);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

typedef struct CapDeadCheck_ {
    LnvWindow *w;
    LnvResult dead_set_res;
    LnvResult dead_get_res;
} CapDeadCheck_;

static void fcap_dead_hook_(WinState *ws, LnvApp *app)
{
    CapDeadCheck_ *dc = (CapDeadCheck_ *)ws->hook_user;
    LnvFrameRateCapMode m = LNV_FRAME_RATE_CAP_NONE;
    float fps = 0.0f;
    LNV_UNUSED(app);
    dc->dead_set_res = lnv_window_set_frame_rate_cap(dc->w, LNV_FRAME_RATE_CAP_FIXED, 60.0f);
    dc->dead_get_res = lnv_window_frame_rate_cap(dc->w, &m, &fps);
}

static void test_frame_rate_cap_api_and_behavior(void)
{
    AppFx f;
    WinState ws;
    CapDeadCheck_ dc;
    LnvWindowDesc wd;
    LnvWindow *w = NULL;
    LnvFrameRateCapMode mode = LNV_FRAME_RATE_CAP_FIXED;
    float fps = -1.0f;
    LnvEvent ev;
    int64_t t0;
    int i;
    memset(&ws, 0, sizeof(ws));
    memset(&dc, 0, sizeof(dc));
    FX_INIT(&f);

    /* Desc tail validation rejects invalid cap without leaking a window. */
    wd = lnv_window_desc_default();
    wd.frame_mode = LNV_FRAME_CONTINUOUS;
    wd.flags = LNV_PLATFORM_WINDOW_HIDDEN;
    wd.user = &ws;
    wd.frame_rate_cap_mode = LNV_FRAME_RATE_CAP_FIXED;
    wd.frame_rate_cap_fps = 0.0f;
    LNV_CHECK_EQ_INT(lnv_window_create(f.app, &wd, &w), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(w == NULL);

    /* Valid tail cap (FIXED, 45 fps) applies on creation. */
    wd.frame_rate_cap_fps = 45.0f;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_window_frame_rate_cap(w, &mode, &fps));
    LNV_CHECK_EQ_U64(mode, LNV_FRAME_RATE_CAP_FIXED);
    LNV_CHECK_NEAR(fps, 45.0f, 1e-4f);

    /* Invalid calls return INVALID_ARGUMENT without changing state. */
    LNV_CHECK_EQ_INT(lnv_window_set_frame_rate_cap(NULL, LNV_FRAME_RATE_CAP_NONE, 0.0f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_window_frame_rate_cap(NULL, &mode, &fps), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_window_frame_rate_cap(w, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_window_set_frame_rate_cap(w, 99u, 60.0f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_window_set_frame_rate_cap(w, LNV_FRAME_RATE_CAP_FIXED, NAN), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_window_set_frame_rate_cap(w, LNV_FRAME_RATE_CAP_FIXED, INFINITY), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_window_set_frame_rate_cap(w, LNV_FRAME_RATE_CAP_FIXED, 0.5f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_window_set_frame_rate_cap(w, LNV_FRAME_RATE_CAP_FIXED, 1001.0f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_window_frame_rate_cap(w, &mode, &fps));
    LNV_CHECK_EQ_U64(mode, LNV_FRAME_RATE_CAP_FIXED);
    LNV_CHECK_NEAR(fps, 45.0f, 1e-4f);

    /* mode != FIXED ignores fps. */
    LNV_CHECK_OK(lnv_window_set_frame_rate_cap(w, LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY, -5.0f));
    LNV_CHECK_OK(lnv_window_frame_rate_cap(w, &mode, &fps));
    LNV_CHECK_EQ_U64(mode, LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY);
    LNV_CHECK_NEAR(fps, 0.0f, 1e-4f);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_DISPLAYS_CHANGED;
    lnv_app_dispatch_event_for_test_(f.app, &ev);
    LNV_CHECK_OK(lnv_window_frame_rate_cap(w, &mode, NULL));
    LNV_CHECK_EQ_U64(mode, LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY);

    /* lnv_app_poll must never sleep and skips frames before the 1 Hz deadline. */
    lnv_platform_window_show(lnv_window_platform(w));
    LNV_CHECK_OK(lnv_window_set_frame_rate_cap(w, LNV_FRAME_RATE_CAP_FIXED, 1.0f));
    ws.frames = 0u;
    t0 = lnv_time_now_ns();
    for (i = 0; i < 4; ++i) LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    LNV_CHECK((lnv_time_now_ns() - t0) < 250 * LNV_NS_PER_MS);
    LNV_CHECK(ws.frames <= 1u);

    /* Destroyed window inside callback returns LNV_ERR_PRECONDITION. */
    LNV_CHECK_OK(lnv_window_set_frame_rate_cap(w, LNV_FRAME_RATE_CAP_NONE, 0.0f));
    dc.w = w;
    ws.hook_user = &dc;
    ws.destroy_in_frame = true;
    ws.frame_hook = fcap_dead_hook_;
    lnv_window_request_frame(w);
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    LNV_CHECK_EQ_INT(dc.dead_set_res, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(dc.dead_get_res, LNV_ERR_PRECONDITION);

    fx_destroy(&f);
}

static bool fx_init_pure_ui_fixed_motion_(AppFx *f, bool *skipped, const LnvLogSink *log_sink)
{
    LnvAppDesc d = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvContextDesc cd = lnv_context_desc_default();
    LnvResult r;
    *skipped = false;
    memset(f, 0, sizeof(*f));
    cd.log = log_sink;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
#if defined(__APPLE__)
    gd.flags = LNV_GPU_DEVICE_DEBUG;
#else
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    d.app_name = "Lunivect app UI tests";
    d.gpu = &gd;
    d.prefs_flags = LNV_APP_PREFS_NO_AUTO_REDUCED_MOTION;
    d.callbacks.user = f;
    d.callbacks.event = fx_event;
    d.callbacks.frame = NULL;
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

/* PR #413 item 1: capped UI window playing a continuous animation must sleep until cap_wake_ns,
 * never spin wait_event(0) in lnv_app_run. Uses NO_AUTO_REDUCED_MOTION so CI hosts with OS
 * animations disabled (e.g. Windows Server SPI_GETCLIENTAREAANIMATION=0) do not collapse the
 * 2 s animation to 1 frame. */
static void test_frame_rate_cap_ui_no_spin(void)
{
    AppFx f;
    bool skipped = false;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *w = NULL;
    LnvUi *ui;
    LnvNode box = {0u};
    LnvValue target = lnv_value_float(0.1f);
    LnvAppCounters c0, c1;
    Quitter q;
    LnvThread *t = NULL;
    int64_t t0, elapsed;
    uint64_t frames, wakeups;

    wd_begin_("conformance.app.frame_rate_cap_ui_no_spin");
    if (!fx_init_pure_ui_fixed_motion_(&f, &skipped, NULL)) {
        wd_end_();
        if (!skipped) lnv_test_failf(__FILE__, __LINE__, "no pure-UI app (see above)");
        return;
    }
    wd_set_app_(f.app);
    wd.title = "Lunivect UI cap no-spin";
    wd.width = 240;
    wd.height = 180;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.ui = true;
    wd.frame_rate_cap_mode = LNV_FRAME_RATE_CAP_FIXED;
    wd.frame_rate_cap_fps = 10.0f;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &w) == LNV_OK && w != NULL);
    ui = lnv_window_ui(w);
    LNV_REQUIRE(ui != NULL);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, box, LNV_PROP_OPACITY, 1.0f));
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), box) == LNV_OK);
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    LNV_CHECK_OK(lnv_node_animate_to(ui, box, LNV_PROP_OPACITY, &target,
                                      2000 * LNV_NS_PER_MS, lnv_easing_preset(LNV_EASE_LINEAR), NULL));

    lnv_app_counters(f.app, &c0);
    q.app = f.app;
    t0 = lnv_time_now_ns();
    LNV_REQUIRE(lnv_thread_create(NULL, quit_later, &q, "quitter", &t) == LNV_OK);
    LNV_CHECK_OK(lnv_app_run(f.app));
    elapsed = lnv_time_now_ns() - t0;
    lnv_thread_join(t);
    lnv_app_counters(f.app, &c1);

    frames = c1.frames - c0.frames;
    wakeups = c1.wakeups - c0.wakeups;
    printf("  ui_cap_no_spin: elapsed=%.0fms frames=%llu wakeups=%llu\n",
           (double)elapsed / 1e6, (unsigned long long)frames, (unsigned long long)wakeups);
    LNV_CHECK(frames >= 3u && frames <= 8u);
    LNV_CHECK(wakeups <= frames * 3u + 3u);

    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}

/* PR #413 item 1 companion: main window capped at 2 fps while floating aux window is uncapped;
 * aux must keep animating without being throttled by main's cap. Fixes animation preference via
 * LNV_APP_PREFS_NO_AUTO_REDUCED_MOTION so behavior is host-independent. */
static void test_frame_rate_cap_main_capped_aux_uncapped(void)
{
    AppFx f;
    bool skipped = false;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *w = NULL;
    LnvUi *ui;
    LnvNode dock = {0u}, p_ed = {0u}, p_insp = {0u}, box = {0u};
    LnvDockPanelDesc pd;
    LnvValue target = lnv_value_float(0.1f);
    LnvFrameStats stats[64];
    uint32_t main_id, float_id, n_stats, i, main_seen = 0u, aux_seen = 0u;
    LnvAppCounters c0, c1;
    Quitter q;
    LnvThread *t = NULL;

    AppStartupLogCap_ log_cap;
    LnvLogSink log_sink;
    memset(&log_cap, 0, sizeof(log_cap));
    memset(&log_sink, 0, sizeof(log_sink));
    log_sink.size = (uint32_t)sizeof(log_sink);
    log_sink.min_level = LNV_LOG_ERROR;
    log_sink.write = app_startup_log_write_;
    log_sink.user = &log_cap;

    wd_begin_("conformance.app.frame_rate_cap_main_capped_aux_uncapped");
    if (!fx_init_pure_ui_fixed_motion_(&f, &skipped, &log_sink)) {
        wd_end_();
        if (!skipped) lnv_test_failf(__FILE__, __LINE__, "no pure-UI app (see above)");
        return;
    }
    wd_set_app_(f.app);
    wd.title = "Lunivect UI cap aux";
    wd.width = 480;
    wd.height = 320;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &w) == LNV_OK && w != NULL);
    main_id = lnv_platform_window_id(lnv_window_platform(w));
    ui = lnv_window_ui(w);
    LNV_REQUIRE(ui != NULL);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p_ed) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p_insp) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_float(ui, box, LNV_PROP_OPACITY, 1.0f));
    LNV_REQUIRE(lnv_node_append(ui, p_insp, box) == LNV_OK);

    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "editor"; pd.title_utf8 = "Editor"; pd.content = p_ed;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "inspector"; pd.title_utf8 = "Inspector"; pd.content = p_insp;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, "editor", LNV_DOCK_DROP_RIGHT, 0.35f));
    poll_n(&f, 2);

    LNV_CHECK_OK(lnv_dock_space_float_panel(ui, dock, "inspector", lnv_rect(80.0f, 80.0f, 280.0f, 200.0f)));
    poll_n(&f, 2);
    float_id = find_floating_window_id_from_stats_(f.app, main_id, 0u);
    LNV_REQUIRE(float_id != 0u);

    /* Cap ONLY the main window at 2 fps; aux stays LNV_FRAME_RATE_CAP_NONE. */
    LNV_CHECK_OK(lnv_window_set_frame_rate_cap(w, LNV_FRAME_RATE_CAP_FIXED, 2.0f));
    LNV_CHECK_OK(lnv_node_animate_to(ui, box, LNV_PROP_OPACITY, &target,
                                      2000 * LNV_NS_PER_MS, lnv_easing_preset(LNV_EASE_LINEAR), NULL));
    lnv_app_counters(f.app, &c0);
    q.app = f.app;
    LNV_REQUIRE(lnv_thread_create(NULL, quit_later, &q, "quitter", &t) == LNV_OK);
    LNV_CHECK_OK(lnv_app_run(f.app));
    lnv_thread_join(t);
    lnv_app_counters(f.app, &c1);

    n_stats = lnv_app_frame_stats(f.app, stats, 64u);
    for (i = 0u; i < n_stats; ++i) {
        if (stats[i].window_id == main_id) main_seen++;
        else if (stats[i].window_id == float_id) aux_seen++;
    }
    printf("  ui_main_capped_aux_uncapped: total_frames=%llu main_in_ring=%u aux_in_ring=%u errors=%u\n",
           (unsigned long long)(c1.frames - c0.frames), (unsigned)main_seen, (unsigned)aux_seen,
           (unsigned)log_cap.error_count);
    LNV_CHECK_EQ_U64(log_cap.error_count, 0u);
    LNV_CHECK(aux_seen >= 4u);
    LNV_CHECK(aux_seen > main_seen);

    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}

/* ---- Per-window present callback tests (RFC-0033 §2.2, §7) ----------------------------------- */

static void test_present_callback_layout_and_queue(void)
{
    LnvAppPresentQueue_ q;
    LnvPresentInfo info, evicted;
    uint64_t fno;

    /* Zero internal/trailing padding layout contract (48 bytes). */
    LNV_CHECK_EQ_U64(sizeof(LnvPresentInfo), 48u);
    LNV_CHECK_EQ_U64(offsetof(LnvPresentInfo, reserved), 12u);
    LNV_CHECK_EQ_U64(offsetof(LnvPresentInfo, frame_number), 16u);
    LNV_CHECK_EQ_U64(offsetof(LnvPresentInfo, t_submit_end_ns), 24u);
    LNV_CHECK_EQ_U64(offsetof(LnvPresentInfo, actual_display_ns), 32u);
    LNV_CHECK_EQ_U64(offsetof(LnvPresentInfo, refresh_period_ns), 40u);

    /* ON_DEMAND idle wait cap: min(4 * monitor_refresh_ns, 100 ms) (RFC-0033 §2.2). */
    LNV_CHECK_EQ_U64((uint64_t)lnv_app_present_idle_cap_ns_(16666667), 66666668u);
    LNV_CHECK_EQ_U64((uint64_t)lnv_app_present_idle_cap_ns_(8333333), 33333332u);
    LNV_CHECK_EQ_U64((uint64_t)lnv_app_present_idle_cap_ns_(6060606), 24242424u);
    LNV_CHECK_EQ_U64((uint64_t)lnv_app_present_idle_cap_ns_(30 * LNV_NS_PER_MS), (uint64_t)(100 * LNV_NS_PER_MS));
    LNV_CHECK_EQ_U64((uint64_t)lnv_app_present_idle_cap_ns_(0), (uint64_t)(100 * LNV_NS_PER_MS));

    /* Ordered single delivery even when feedback arrives out of order. */
    memset(&q, 0, sizeof(q));
    LNV_CHECK(!lnv_app_present_queue_push_(&q, 7u, 1u, 1000, 16666667, &evicted));
    LNV_CHECK(!lnv_app_present_queue_push_(&q, 7u, 2u, 2000, 16666667, &evicted));
    LNV_CHECK(lnv_app_present_queue_complete_(&q, 2u, 20000, LNV_PRESENT_INFO_DISPLAY_TIME_VALID));
    /* Frame 1 is not ready yet -> frame 2 must wait so order stays ascending. */
    LNV_CHECK(!lnv_app_present_queue_pop_ready_(&q, 7u, 5000, &info));
    LNV_CHECK(lnv_app_present_queue_complete_(&q, 1u, 15000, LNV_PRESENT_INFO_DISPLAY_TIME_VALID));
    LNV_CHECK(lnv_app_present_queue_pop_ready_(&q, 7u, 5000, &info));
    LNV_CHECK_EQ_U64(info.frame_number, 1u);
    LNV_CHECK_EQ_U64(info.window_id, 7u);
    LNV_CHECK_EQ_U64((uint64_t)info.actual_display_ns, 15000u);
    LNV_CHECK((info.flags & LNV_PRESENT_INFO_DISPLAY_TIME_VALID) != 0u);
    LNV_CHECK(lnv_app_present_queue_pop_ready_(&q, 7u, 5000, &info));
    LNV_CHECK_EQ_U64(info.frame_number, 2u);
    LNV_CHECK_EQ_U64((uint64_t)info.actual_display_ns, 20000u);
    LNV_CHECK(!lnv_app_present_queue_pop_ready_(&q, 7u, 5000, &info));

    /* Timeout fallback clears DISPLAY_TIME_VALID and reports actual_display_ns = -1. */
    LNV_CHECK(!lnv_app_present_queue_push_(&q, 3u, 10u, 1000, 16666667, &evicted));
    LNV_CHECK_EQ_U64((uint64_t)lnv_app_present_queue_earliest_deadline_(&q, 2000), 66667668u);
    LNV_CHECK(!lnv_app_present_queue_pop_ready_(&q, 3u, 66667667, &info));
    LNV_CHECK(lnv_app_present_queue_pop_ready_(&q, 3u, 66667668, &info));
    LNV_CHECK_EQ_U64(info.frame_number, 10u);
    LNV_CHECK_EQ_INT(info.flags, 0u);
    LNV_CHECK(info.actual_display_ns == -1);

    /* Deadline uses monitor refresh period, NOT the frame-cap period stored in LnvPresentInfo. */
    lnv_app_present_queue_clear_(&q);
    LNV_CHECK(!lnv_app_present_queue_push_sc_(&q, 5u, 20u, 20u, 1000, 4166667, 6060606, &evicted));
    LNV_CHECK_EQ_U64((uint64_t)lnv_app_present_queue_earliest_deadline_(&q, 2000), 24243424u);
    LNV_CHECK(!lnv_app_present_queue_pop_ready_(&q, 5u, 24243423, &info));
    LNV_CHECK(lnv_app_present_queue_pop_ready_(&q, 5u, 24243424, &info));
    LNV_CHECK_EQ_U64((uint64_t)info.refresh_period_ns, 4166667u);
    LNV_CHECK(info.actual_display_ns == -1);

    /* Negative actual_display_ns clears DISPLAY_TIME_VALID even if backend passed the bit. */
    LNV_CHECK(!lnv_app_present_queue_push_(&q, 3u, 11u, 1000, 16666667, &evicted));
    LNV_CHECK(lnv_app_present_queue_complete_(&q, 11u, -1, LNV_PRESENT_INFO_DISPLAY_TIME_VALID | LNV_PRESENT_INFO_DROPPED));
    LNV_CHECK(lnv_app_present_queue_pop_ready_(&q, 3u, 1000, &info));
    LNV_CHECK((info.flags & LNV_PRESENT_INFO_DISPLAY_TIME_VALID) == 0u);
    LNV_CHECK((info.flags & LNV_PRESENT_INFO_DROPPED) != 0u);
    LNV_CHECK(info.actual_display_ns == -1);

    /* Bounded 64-entry overflow emits oldest record with -1 without losing ascending count. */
    lnv_app_present_queue_clear_(&q);
    for (fno = 1u; fno <= LNV_APP_PRESENT_QUEUE_CAP; ++fno) {
        LNV_CHECK(!lnv_app_present_queue_push_(&q, 9u, fno, (int64_t)fno * 1000, 16666667, &evicted));
    }
    LNV_CHECK(lnv_app_present_queue_push_(&q, 9u, 65u, 65000, 16666667, &evicted));
    LNV_CHECK_EQ_U64(evicted.frame_number, 1u);
    LNV_CHECK(evicted.actual_display_ns == -1);
    LNV_CHECK_EQ_U64(q.overflow_count, 1u);
    LNV_CHECK_EQ_U64(q.count, LNV_APP_PRESENT_QUEUE_CAP);

    /* RFC-0033 §2.3: LnvGpuPresentFeedback fixed 24-byte layout and flush-older-on-N rule. */
    LNV_CHECK_EQ_U64(sizeof(LnvGpuPresentFeedback), 24u);
    LNV_CHECK_EQ_U64(offsetof(LnvGpuPresentFeedback, present), 0u);
    LNV_CHECK_EQ_U64(offsetof(LnvGpuPresentFeedback, display_ns), 8u);
    LNV_CHECK_EQ_U64(offsetof(LnvGpuPresentFeedback, flags), 16u);
    LNV_CHECK_EQ_U64(offsetof(LnvGpuPresentFeedback, reserved), 20u);

    lnv_app_present_queue_clear_(&q);
    LNV_CHECK(!lnv_app_present_queue_push_sc_(&q, 4u, 101u, 11u, 1000, 16666667, 16666667, &evicted));
    LNV_CHECK(!lnv_app_present_queue_push_sc_(&q, 4u, 102u, 12u, 2000, 16666667, 16666667, &evicted));
    LNV_CHECK(!lnv_app_present_queue_push_sc_(&q, 4u, 103u, 13u, 3000, 16666667, 16666667, &evicted));
    /* Feedback arrives for sc_present 13 -> 11 and 12 must immediately become ready with -1. */
    LNV_CHECK(lnv_app_present_queue_apply_feedback_(&q, 13u, 25000, 0u));
    LNV_CHECK(lnv_app_present_queue_pop_ready_(&q, 4u, 3001, &info));
    LNV_CHECK_EQ_U64(info.frame_number, 101u);
    LNV_CHECK_EQ_U64(info.flags, 0u);
    LNV_CHECK(info.actual_display_ns == -1);
    LNV_CHECK(lnv_app_present_queue_pop_ready_(&q, 4u, 3001, &info));
    LNV_CHECK_EQ_U64(info.frame_number, 102u);
    LNV_CHECK_EQ_U64(info.flags, 0u);
    LNV_CHECK(info.actual_display_ns == -1);
    LNV_CHECK(lnv_app_present_queue_pop_ready_(&q, 4u, 3001, &info));
    LNV_CHECK_EQ_U64(info.frame_number, 103u);
    LNV_CHECK_EQ_U64(info.flags, LNV_PRESENT_INFO_DISPLAY_TIME_VALID);
    LNV_CHECK_EQ_U64((uint64_t)info.actual_display_ns, 25000u);
    LNV_CHECK(!lnv_app_present_queue_pop_ready_(&q, 4u, 3001, &info));

    /* DROPPED flag clears DISPLAY_TIME_VALID and sets actual_display_ns = -1. */
    LNV_CHECK(!lnv_app_present_queue_push_sc_(&q, 4u, 104u, 14u, 4000, 16666667, 16666667, &evicted));
    LNV_CHECK(lnv_app_present_queue_apply_feedback_(&q, 14u, 30000, LNV_GPU_PRESENT_FEEDBACK_DROPPED));
    LNV_CHECK(lnv_app_present_queue_pop_ready_(&q, 4u, 4001, &info));
    LNV_CHECK_EQ_U64(info.flags, LNV_PRESENT_INFO_DROPPED);
    LNV_CHECK(info.actual_display_ns == -1);

    /* Android's Vulkan tells of a frame with the fifth or the eighth after it (KI-2275): while they follow each other it is waited for ... */
    lnv_app_present_queue_clear_(&q);
    for (fno = 1u; fno <= 8u; ++fno) {
        LNV_CHECK(!lnv_app_present_queue_push_sc_(&q, 6u, fno, fno, (int64_t)fno * 8333333, 8333333, 8333333, &evicted));
        LNV_CHECK(!lnv_app_present_queue_pop_ready_(&q, 6u, (int64_t)fno * 8333333, &info));
        LNV_CHECK_EQ_U64((uint64_t)lnv_app_present_queue_earliest_deadline_(&q, 0), fno * 8333333u + 33333332u);
    }
    LNV_CHECK(lnv_app_present_queue_apply_feedback_(&q, 1u, 25000000, 0u));
    LNV_CHECK(lnv_app_present_queue_pop_ready_(&q, 6u, 8 * 8333333, &info));
    LNV_CHECK_EQ_U64(info.frame_number, 1u);
    LNV_CHECK_EQ_U64((uint64_t)info.actual_display_ns, 25000000u);
    /* ... when they stop, no longer than for the last one alone ... */
    LNV_CHECK(!lnv_app_present_queue_pop_ready_(&q, 6u, 8 * 8333333 + 33333331, &info));
    for (fno = 2u; fno <= 8u; ++fno) {
        LNV_CHECK(lnv_app_present_queue_pop_ready_(&q, 6u, 8 * 8333333 + 33333332, &info));
        LNV_CHECK_EQ_U64(info.frame_number, fno);
        LNV_CHECK(info.actual_display_ns == -1);
    }
    /* ... and if nothing is said while they go on, not forever. */
    for (fno = 1u; fno <= 30u; ++fno) {
        LNV_CHECK(!lnv_app_present_queue_push_sc_(&q, 6u, fno, fno, (int64_t)fno * 8333333, 8333333, 8333333, &evicted));
        while (lnv_app_present_queue_pop_ready_(&q, 6u, (int64_t)fno * 8333333, &info)) LNV_CHECK(info.actual_display_ns == -1);
        LNV_CHECK(q.count <= 14u);
    }
    LNV_CHECK_EQ_U64(q.count, 14u);

    lnv_app_present_queue_clear_(&q);
    LNV_CHECK_EQ_U64(q.count, 0u);
}

typedef struct PresentCbSpy_ {
    LnvWindow *w;
    uint32_t calls;
    uint64_t last_frame;
    uint32_t last_win_id;
    int64_t last_display_ns;
    uint32_t last_flags;
    uint32_t last_reserved;
    uint32_t last_size;
    bool clear_in_cb;
    bool destroy_in_cb;
    LnvResult reent_res;
} PresentCbSpy_;

static void present_cb_spy_(const LnvPresentInfo *info, void *user)
{
    PresentCbSpy_ *s = (PresentCbSpy_ *)user;
    if (s->calls > 0u) LNV_CHECK(info->frame_number > s->last_frame);
    s->calls++;
    s->last_frame = info->frame_number;
    s->last_win_id = info->window_id;
    s->last_display_ns = info->actual_display_ns;
    s->last_flags = info->flags;
    s->last_reserved = info->reserved;
    s->last_size = info->size;
    if (s->clear_in_cb) {
        s->clear_in_cb = false;
        s->reent_res = lnv_window_set_present_callback(s->w, NULL, NULL);
    } else if (s->destroy_in_cb) {
        s->destroy_in_cb = false;
        lnv_window_destroy(s->w);
        s->reent_res = lnv_window_set_present_callback(s->w, present_cb_spy_, s);
    }
}

static void wait_for_present_cb_(LnvApp *app, const PresentCbSpy_ *spy, uint32_t target)
{
    int64_t t0 = lnv_time_now_ns();
    while (spy->calls < target && (lnv_time_now_ns() - t0) < 1000 * LNV_NS_PER_MS) {
        LNV_CHECK_OK(lnv_app_poll(app, NULL));
        if (spy->calls < target) lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }
}

/* Until the callback has done what `flag` asks for. */
static void wait_for_present_flag_(LnvApp *app, const bool *flag)
{
    int64_t t0 = lnv_time_now_ns();
    while (*flag && (lnv_time_now_ns() - t0) < 5000 * LNV_NS_PER_MS) {
        LNV_CHECK_OK(lnv_app_poll(app, NULL));
        if (*flag) lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }
    LNV_CHECK(!*flag);
}

/* The system can want a frame of its own meanwhile (KI-2107), so the calls are not counted from the requests. */
static void test_present_callback_api_and_reentrancy(void)
{
    AppFx f;
    WinState ws;
    PresentCbSpy_ spy;
    LnvWindow *w = NULL;
    LnvFrameStats stats[16];
    uint32_t n_stats, i, wid, calls;
    bool found_match = false;
    memset(&ws, 0, sizeof(ws));
    memset(&spy, 0, sizeof(spy));
    FX_INIT(&f);

    LNV_CHECK_EQ_INT(lnv_window_set_present_callback(NULL, present_cb_spy_, &spy), LNV_ERR_INVALID_ARGUMENT);
    w = mk_window(&f, &ws, LNV_FRAME_ON_DEMAND, 160, 120, 0);
    LNV_REQUIRE(w != NULL);
    wid = lnv_window_id(w);
    spy.w = w;

    LNV_CHECK_OK(lnv_window_set_present_callback(w, present_cb_spy_, &spy));
    for (i = 0u; i < 3u; ++i) {
        lnv_window_request_frame(w);
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    }
    wait_for_present_cb_(f.app, &spy, 3u);
    LNV_CHECK(spy.calls >= 3u);
    LNV_CHECK_EQ_U64(spy.last_size, 48u);
    LNV_CHECK_EQ_U64(spy.last_win_id, wid);
    LNV_CHECK_EQ_U64(spy.last_reserved, 0u);
    LNV_CHECK((spy.last_flags & ~(LNV_PRESENT_INFO_DISPLAY_TIME_VALID | LNV_PRESENT_INFO_DROPPED)) == 0u);
    if ((spy.last_flags & LNV_PRESENT_INFO_DISPLAY_TIME_VALID) != 0u) {
        LNV_CHECK(spy.last_display_ns >= 0);
    } else {
        LNV_CHECK(spy.last_display_ns == -1);
    }

    /* frame_number matches LnvFrameStats. */
    n_stats = lnv_app_frame_stats(f.app, stats, 16u);
    for (i = 0u; i < n_stats; ++i) {
        if (stats[i].window_id == wid && stats[i].frame_number == spy.last_frame) {
            found_match = true;
            break;
        }
    }
    LNV_CHECK(found_match);

    /* Clearing inside callback succeeds and suppresses subsequent frames. */
    spy.clear_in_cb = true;
    lnv_window_request_frame(w);
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    wait_for_present_flag_(f.app, &spy.clear_in_cb);
    LNV_CHECK_OK(spy.reent_res);
    calls = spy.calls;
    lnv_window_request_frame(w);
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    lnv_sleep_ns(30 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    LNV_CHECK_EQ_U64(spy.calls, calls);

    /* Re-register and destroy inside callback -> deferred destroy via app->depth, PRECONDITION after. */
    LNV_CHECK_OK(lnv_window_set_present_callback(w, present_cb_spy_, &spy));
    spy.destroy_in_cb = true;
    lnv_window_request_frame(w);
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    wait_for_present_flag_(f.app, &spy.destroy_in_cb);
    LNV_CHECK_EQ_U64(spy.calls, calls + 1u);
    LNV_CHECK_EQ_INT(spy.reent_res, LNV_ERR_PRECONDITION);

    fx_destroy(&f);
}

#if defined(_WIN32)
typedef struct DxgiFeedbackSpy_ {
    LnvApp *app;
    uint32_t target_frames;
    uint32_t calls;
    uint32_t valid_count;
    uint32_t dropped_count;
    uint32_t unknown_count;
    uint32_t bad_window_count;
    uint32_t nonmono_count;
    uint64_t last_frame;
    int64_t last_valid_display_ns;
    int64_t min_delta_ns;
    int64_t max_delta_ns;
    bool has_valid;
} DxgiFeedbackSpy_;

static void dxgi_feedback_cb_(const LnvPresentInfo *info, void *user)
{
    DxgiFeedbackSpy_ *s = (DxgiFeedbackSpy_ *)user;
    if (s->calls > 0u) LNV_CHECK(info->frame_number > s->last_frame);
    s->last_frame = info->frame_number;
    s->calls++;
    LNV_CHECK_EQ_U64(info->size, 48u);
    LNV_CHECK_EQ_U64(info->reserved, 0u);
    if ((info->flags & LNV_PRESENT_INFO_DROPPED) != 0u) {
        s->dropped_count++;
    }
    if ((info->flags & LNV_PRESENT_INFO_DISPLAY_TIME_VALID) != 0u) {
        int64_t delta = info->actual_display_ns - info->t_submit_end_ns;
        s->valid_count++;
        if (delta < 0 || delta > 100 * LNV_NS_PER_MS) {
            s->bad_window_count++;
            printf("    [dxgi-fb] frame=%llu delta=%.3f ms (OUT OF RANGE)\n",
                   (unsigned long long)info->frame_number, (double)delta / 1e6);
        }
        if (s->has_valid) {
            if (info->actual_display_ns < s->last_valid_display_ns) {
                s->nonmono_count++;
                printf("    [dxgi-fb] frame=%llu display_ns went backward by %.3f ms\n",
                       (unsigned long long)info->frame_number,
                       (double)(s->last_valid_display_ns - info->actual_display_ns) / 1e6);
            }
            if (delta < s->min_delta_ns) s->min_delta_ns = delta;
            if (delta > s->max_delta_ns) s->max_delta_ns = delta;
        } else {
            s->min_delta_ns = delta;
            s->max_delta_ns = delta;
            s->has_valid = true;
        }
        s->last_valid_display_ns = info->actual_display_ns;
    } else {
        LNV_CHECK(info->actual_display_ns == -1);
        s->unknown_count++;
    }
    if (s->calls >= s->target_frames && s->app != NULL) {
        lnv_app_quit(s->app);
    }
}

static void run_dxgi_feedback_backend_(LnvGpuBackend backend, const char *label)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvWindow *w = NULL;
    WinState ws;
    DxgiFeedbackSpy_ spy;
    LnvResult r;
    int64_t t0;
    LnvPlatform *plat = NULL;
    LnvGpuDevice *dev = NULL;
    LnvPlatformWindow *tpw = NULL;
    LnvGpuSwapchain *tsc = NULL;
    LnvGpuCaps caps;
    memset(&ws, 0, sizeof(ws));
    memset(&spy, 0, sizeof(spy));

    if (lnv_context_create(&cd, &ctx) != LNV_OK) return;
    gd.backend = backend;
    gd.flags = 0u;
    ad.app_name = "Lunivect DXGI feedback test";
    ad.gpu = &gd;
    ad.callbacks.frame = fx_frame;
    r = lnv_app_create(ctx, &ad, &app);
    if (r != LNV_OK) {
        gd.flags = LNV_GPU_DEVICE_SOFTWARE;
        r = lnv_app_create(ctx, &ad, &app);
    }
    if (r != LNV_OK) {
        printf("  [dxgi-fb %s] skipped: app create returned %s\n", label, lnv_result_name(r));
        lnv_context_destroy(ctx);
        return;
    }
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(lnv_app_device(app), &caps));

    wd.title = "dxgi-fb";
    wd.width = 160;
    wd.height = 120;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.present_mode = LNV_GPU_PRESENT_FIFO;
    wd.user = &ws;
    ws.animate_left = 59; /* 60 frames total */
    spy.app = NULL;
    spy.target_frames = 60u;

    r = lnv_window_create(app, &wd, &w);
    if (r != LNV_OK) {
        printf("  [dxgi-fb %s] skipped: window create returned %s\n", label, lnv_result_name(r));
        lnv_app_destroy(app);
        lnv_context_destroy(ctx);
        return;
    }
    LNV_CHECK_OK(lnv_window_set_present_callback(w, dxgi_feedback_cb_, &spy));
    lnv_window_request_frame(w);

    t0 = lnv_time_now_ns();
    while (spy.calls < 60u && (lnv_time_now_ns() - t0) < 10 * LNV_NS_PER_SEC) {
        bool q = false;
        r = lnv_app_poll(app, &q);
        if (r != LNV_OK || q) break;
        if (ws.frames >= 60u && spy.calls < 60u) {
            lnv_sleep_ns(2 * LNV_NS_PER_MS);
        } else {
            lnv_sleep_ns(1 * LNV_NS_PER_MS);
        }
    }
    printf("  [dxgi-fb %s] hw=%d frames=%u cb=%u valid=%u (%.1f%%) dropped=%u unknown=%u bad_win=%u nonmono=%u delta=[%.3f, %.3f] ms\n",
           label, caps.software ? 0 : 1, ws.frames, spy.calls, spy.valid_count,
           spy.calls > 0u ? (100.0 * (double)spy.valid_count / (double)spy.calls) : 0.0,
           spy.dropped_count,
           spy.unknown_count, spy.bad_window_count, spy.nonmono_count,
           spy.has_valid ? (double)spy.min_delta_ns / 1e6 : 0.0,
           spy.has_valid ? (double)spy.max_delta_ns / 1e6 : 0.0);
    LNV_CHECK_EQ_U64(ws.frames, 60u);
    LNV_CHECK_EQ_U64(spy.calls, 60u);
    LNV_CHECK_EQ_U64(spy.bad_window_count, 0u);
    LNV_CHECK_EQ_U64(spy.nonmono_count, 0u);
    if (!caps.software) {
        LNV_CHECK(spy.valid_count > 0u);
    }
    /* Non-blocking #1/#2: register callback while device is lost, recover, verify feedback works. */
    {
        DxgiFeedbackSpy_ spy2;
        uint32_t frames0 = ws.frames;
        memset(&spy2, 0, sizeof(spy2));
        spy2.app = NULL;
        spy2.target_frames = 15u;
        LNV_CHECK_OK(lnv_window_set_present_callback(w, NULL, NULL));
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(lnv_app_device(app)));
        LNV_CHECK_OK(lnv_window_set_present_callback(w, dxgi_feedback_cb_, &spy2));
        ws.animate_left = 14;
        lnv_window_request_frame(w);
        t0 = lnv_time_now_ns();
        while (spy2.calls < 15u && (lnv_time_now_ns() - t0) < 5 * LNV_NS_PER_SEC) {
            bool q = false;
            r = lnv_app_poll(app, &q);
            if (r != LNV_OK || q) break;
            lnv_sleep_ns(2 * LNV_NS_PER_MS);
        }
        printf("  [dxgi-fb %s post-loss] frames=%u cb=%u valid=%u (%.1f%%) dropped=%u unknown=%u\n",
               label, ws.frames - frames0, spy2.calls, spy2.valid_count,
               spy2.calls > 0u ? (100.0 * (double)spy2.valid_count / (double)spy2.calls) : 0.0,
               spy2.dropped_count, spy2.unknown_count);
        LNV_CHECK_EQ_U64(spy2.calls, 15u);
        LNV_CHECK_EQ_U64(spy2.bad_window_count, 0u);
        LNV_CHECK_EQ_U64(spy2.nonmono_count, 0u);
        if (!caps.software) {
            LNV_CHECK(spy2.valid_count > 0u);
        }
    }
    lnv_window_destroy(w);

    /* Probe DirectComposition transparent swapchain feedback support empirically. */
    plat = lnv_app_platform(app);
    dev = lnv_app_device(app);
    if ((caps.features & LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN) != 0u) {
        LnvPlatformWindowDesc pwd = lnv_platform_window_desc_default();
        pwd.title = "dcomp-fb";
        pwd.width = 128;
        pwd.height = 96;
        pwd.flags = LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_BORDERLESS;
        if (lnv_platform_window_create(plat, &pwd, &tpw) == LNV_OK) {
            LnvGpuSwapchainDesc sd = lnv_gpu_swapchain_desc_default();
            if (lnv_platform_window_native_surface(tpw, &sd.surface) == LNV_OK) {
                sd.width = 128u;
                sd.height = 96u;
                sd.present_mode = LNV_GPU_PRESENT_FIFO;
                sd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
                if (lnv_gpu_swapchain_create(dev, &sd, &tsc) == LNV_OK) {
                    LnvResult en = lnv_gpu_swapchain_set_present_feedback(tsc, true);
                    uint32_t dcomp_valid = 0u, dcomp_polls = 0u, fi;
                    if (en == LNV_OK) {
                        uint64_t pc_before = 0u, pc_after = 0u;
                        for (fi = 0u; fi < 15u; ++fi) {
                            LnvGpuTexture bt = {0};
                            LnvGpuPresentFeedback fbs[8];
                            uint32_t nfb, k;
                            if (lnv_gpu_begin_frame(dev, NULL) == LNV_OK) {
                                if (lnv_gpu_swapchain_acquire(tsc, &bt) == LNV_OK) {
                                    (void)lnv_gpu_swapchain_present(tsc);
                                }
                                (void)lnv_gpu_end_frame(dev);
                            }
                            lnv_sleep_ns(16 * LNV_NS_PER_MS);
                            nfb = lnv_gpu_swapchain_poll_present_feedback(tsc, fbs, 8u);
                            dcomp_polls += nfb;
                            for (k = 0u; k < nfb; ++k) {
                                if (fbs[k].display_ns >= 0) dcomp_valid++;
                            }
                        }
                        pc_before = lnv_gpu_swapchain_present_count(tsc);
                        LNV_CHECK_OK(lnv_gpu_swapchain_resize(tsc, 144u, 108u));
                        pc_after = lnv_gpu_swapchain_present_count(tsc);
                        LNV_CHECK_EQ_U64(pc_after, pc_before);
                        LNV_CHECK(pc_before == 15u);
                        /* Verify feedback stays active and monotonic after resize. */
                        if (lnv_gpu_begin_frame(dev, NULL) == LNV_OK) {
                            LnvGpuTexture bt = {0};
                            if (lnv_gpu_swapchain_acquire(tsc, &bt) == LNV_OK) {
                                (void)lnv_gpu_swapchain_present(tsc);
                            }
                            (void)lnv_gpu_end_frame(dev);
                        }
                        LNV_CHECK_EQ_U64(lnv_gpu_swapchain_present_count(tsc), pc_before + 1u);
                        (void)lnv_gpu_swapchain_set_present_feedback(tsc, false);
                    }
                    printf("  [dxgi-fb %s dcomp] set_enabled=%s polls=%u valid=%u\n",
                           label, lnv_result_name(en), dcomp_polls, dcomp_valid);
                    lnv_gpu_swapchain_destroy(tsc);
                }
            }
            lnv_platform_window_destroy(tpw);
        }
    }

    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
}

static void test_dxgi_present_feedback(void)
{
    wd_begin_("conformance.app.dxgi_present_feedback");
    run_dxgi_feedback_backend_(LNV_GPU_BACKEND_D3D11, "d3d11");
    run_dxgi_feedback_backend_(LNV_GPU_BACKEND_D3D12, "d3d12");
    wd_end_();
}

static void test_dxgi_present_feedback_math(void)
{
    LnvDxgiFeedback_ fb;
    DXGI_FRAME_STATISTICS st;
    LnvGpuPresentFeedback out[2];
    int64_t t_qpc = 1000000000ll;
    int64_t expected_sync_ns;
    int64_t refresh_ns;
    uint32_t n;

    memset(&fb, 0, sizeof(fb));
    memset(&st, 0, sizeof(st));
    fb.qpc_freq = 10000000ll; /* 10 MHz => 100 ns per tick */

    /* Device-loss HRESULTs must map to LNV_ERR_DEVICE_LOST (not UNSUPPORTED). */
    LNV_CHECK_EQ_INT(lnv_dxgi_fb_set_enabled_(&fb, NULL, true, 0u, DXGI_ERROR_DEVICE_REMOVED, S_OK, 0u),
                     LNV_ERR_DEVICE_LOST);
    LNV_CHECK_EQ_INT(lnv_dxgi_fb_set_enabled_(&fb, NULL, true, 0u, S_OK, DXGI_ERROR_DEVICE_RESET, 0u),
                     LNV_ERR_DEVICE_LOST);
    LNV_CHECK_EQ_INT(lnv_dxgi_fb_set_enabled_(&fb, NULL, true, 0u, DXGI_ERROR_DEVICE_HUNG, S_OK, 0u),
                     LNV_ERR_DEVICE_LOST);
    LNV_CHECK_EQ_INT(lnv_dxgi_fb_set_enabled_(&fb, NULL, true, 0u, DXGI_ERROR_UNSUPPORTED, S_OK, 0u),
                     LNV_ERR_UNSUPPORTED);

    /* Enable at present_count=100, DXGI pc=50; present 51, 52, 53. */
    LNV_CHECK_OK(lnv_dxgi_fb_set_enabled_(&fb, NULL, true, 100u, S_OK, S_OK, 50u));
    refresh_ns = fb.est_refresh_ns;
    LNV_CHECK(refresh_ns == 16666667);
    lnv_dxgi_fb_on_present_(&fb, S_OK, S_OK, 51u);
    lnv_dxgi_fb_on_present_(&fb, S_OK, S_OK, 52u);
    lnv_dxgi_fb_on_present_(&fb, S_OK, S_OK, 53u);
    LNV_CHECK_EQ_U64(fb.next_lnv_present, 104u);

    /* Stats for PresentCount=52, PresentRefreshCount=1000, SyncRefreshCount=1002 => -2 * period. */
    st.PresentCount = 52u;
    st.PresentRefreshCount = 1000u;
    st.SyncRefreshCount = 1002u;
    st.SyncQPCTime.QuadPart = t_qpc;
    expected_sync_ns = lnv_dxgi_qpc_to_ns_(t_qpc, fb.qpc_freq);
    n = lnv_dxgi_fb_consume_(&fb, S_OK, &st, out, 2u);
    LNV_CHECK_EQ_U64(n, 1u);
    LNV_CHECK_EQ_U64(out[0].present, 102u);
    LNV_CHECK_EQ_U64((uint64_t)out[0].display_ns, (uint64_t)(expected_sync_ns - 2 * refresh_ns));

    /* Feeding the exact same stats again must return 0. */
    n = lnv_dxgi_fb_consume_(&fb, S_OK, &st, out, 2u);
    LNV_CHECK_EQ_U64(n, 0u);

    /* DXGI_STATUS_OCCLUDED increments next_lnv_present without pushing a mapping entry. */
    lnv_dxgi_fb_on_present_(&fb, DXGI_STATUS_OCCLUDED, S_OK, 54u);
    LNV_CHECK_EQ_U64(fb.next_lnv_present, 105u);
    st.PresentCount = 54u;
    st.PresentRefreshCount = 1004u;
    st.SyncRefreshCount = 1004u;
    st.SyncQPCTime.QuadPart = t_qpc + 333333;
    LNV_CHECK_EQ_U64(lnv_dxgi_fb_consume_(&fb, S_OK, &st, out, 2u), 0u);

    /* DISJOINT resets baseline and re-queries fallback refresh rate (simulating 165 Hz -> 60 Hz). */
    fb.fallback_refresh_ns = 6060606;
    fb.est_refresh_ns = 6060606;
    fb.has_sync_baseline = true;
    LNV_CHECK_EQ_U64(lnv_dxgi_fb_consume_(&fb, DXGI_ERROR_FRAME_STATISTICS_DISJOINT, &st, out, 2u), 0u);
    LNV_CHECK(!fb.has_sync_baseline);
    LNV_CHECK_EQ_U64((uint64_t)fb.fallback_refresh_ns, 16666667u);
    LNV_CHECK_EQ_U64((uint64_t)fb.est_refresh_ns, 16666667u);

    /* 32-bit PresentCount wraparound 0xFFFFFFFF -> 0. */
    LNV_CHECK_OK(lnv_dxgi_fb_set_enabled_(&fb, NULL, true, 200u, S_OK, S_OK, 0xFFFFFFFEu));
    lnv_dxgi_fb_on_present_(&fb, S_OK, S_OK, 0xFFFFFFFFu);
    lnv_dxgi_fb_on_present_(&fb, S_OK, S_OK, 0u);
    st.PresentCount = 0u;
    st.PresentRefreshCount = 2001u;
    st.SyncRefreshCount = 2001u;
    st.SyncQPCTime.QuadPart = t_qpc + 1000000;
    n = lnv_dxgi_fb_consume_(&fb, S_OK, &st, out, 2u);
    LNV_CHECK_EQ_U64(n, 1u);
    LNV_CHECK_EQ_U64(out[0].present, 202u);
    LNV_CHECK_EQ_U64((uint64_t)out[0].display_ns, (uint64_t)lnv_dxgi_qpc_to_ns_(st.SyncQPCTime.QuadPart, fb.qpc_freq));

    /* Resize without PresentCount rollback resets sync baseline and preserves pending entries. */
    LNV_CHECK_OK(lnv_dxgi_fb_set_enabled_(&fb, NULL, true, 300u, S_OK, S_OK, 10u));
    lnv_dxgi_fb_on_present_(&fb, S_OK, S_OK, 11u);
    fb.has_sync_baseline = true;
    fb.fallback_refresh_ns = 6060606;
    fb.est_refresh_ns = 6060606;
    lnv_dxgi_fb_on_resize_(&fb, S_OK, 11u);
    LNV_CHECK(!fb.has_sync_baseline);
    LNV_CHECK_EQ_U64(fb.map_count, 1u);
    LNV_CHECK_EQ_U64((uint64_t)fb.est_refresh_ns, 16666667u);
    st.PresentCount = 11u;
    st.PresentRefreshCount = 3001u;
    st.SyncRefreshCount = 3001u;
    st.SyncQPCTime.QuadPart = t_qpc + 2000000;
    n = lnv_dxgi_fb_consume_(&fb, S_OK, &st, out, 2u);
    LNV_CHECK_EQ_U64(n, 1u);
    LNV_CHECK_EQ_U64(out[0].present, 301u);

    /* Resize with PresentCount rollback clears pending map and re-anchors baseline. */
    lnv_dxgi_fb_on_present_(&fb, S_OK, S_OK, 12u);
    LNV_CHECK_EQ_U64(fb.map_count, 1u);
    fb.has_sync_baseline = true;
    lnv_dxgi_fb_on_resize_(&fb, S_OK, 0u);
    LNV_CHECK(!fb.has_sync_baseline);
    LNV_CHECK_EQ_U64(fb.map_count, 0u);
    LNV_CHECK_EQ_U64(fb.last_seen_dxgi_pc, 0u);
    LNV_CHECK_EQ_U64(fb.last_reported_dxgi_pc, 0u);
    lnv_dxgi_fb_on_present_(&fb, S_OK, S_OK, 1u);
    st.PresentCount = 1u;
    st.PresentRefreshCount = 3010u;
    st.SyncRefreshCount = 3010u;
    st.SyncQPCTime.QuadPart = t_qpc + 3000000;
    n = lnv_dxgi_fb_consume_(&fb, S_OK, &st, out, 2u);
    LNV_CHECK_EQ_U64(n, 1u);
    LNV_CHECK_EQ_U64(out[0].present, 303u);
}
#endif

static struct {
    bool refuse_fb;
    int64_t fb_delay_ns;
    int busy_left;
    LnvGpuSwapchain *fb_sc;
    struct { uint64_t n; int64_t t; } pres[128];
    uint32_t pres_n;
    bool owed;
    bool saw_infinite_sleep_while_owed;
    LnvWindow *cb_win;
    LnvWindow *win_b;
    uint32_t cb_calls;
    uint64_t cb_order[64];
    int64_t last_frame_ns;
    int64_t max_gap_ns;
} g_r85_;

static LnvResult r85_set_fb_(LnvGpuSwapchain *sc, bool on)
{
    if (on && g_r85_.refuse_fb) return LNV_ERR_UNSUPPORTED;
    if (on) g_r85_.fb_sc = sc;
    return LNV_OK;
}

static uint32_t r85_poll_fb_(LnvGpuSwapchain *sc, LnvGpuPresentFeedback *out, uint32_t cap)
{
    uint32_t i, n = 0u;
    int64_t now = lnv_time_now_ns();
    LNV_UNUSED(sc);
    for (i = 0u; i < g_r85_.pres_n && n < cap; ++i) {
        if (now < g_r85_.pres[i].t + g_r85_.fb_delay_ns) break;
        out[n].present = g_r85_.pres[i].n;
        out[n].display_ns = g_r85_.pres[i].t;
        out[n].flags = 0u;
        out[n].reserved = 0u;
        n++;
    }
    if (n > 0u) {
        memmove(g_r85_.pres, g_r85_.pres + n, (g_r85_.pres_n - n) * sizeof(g_r85_.pres[0]));
        g_r85_.pres_n -= n;
    }
    return n;
}

static LnvResult r85_acquire_(LnvGpuSwapchain *sc, LnvGpuTexture *out_tex)
{
    if (g_r85_.busy_left > 0) {
        g_r85_.busy_left--;
        return LNV_ERR_BUSY;
    }
    return lnv_gpu_swapchain_acquire(sc, out_tex);
}

static void r85_on_present_(LnvGpuSwapchain *sc, LnvResult r)
{
    if (r == LNV_OK && sc == g_r85_.fb_sc && g_r85_.pres_n < 128u) {
        g_r85_.pres[g_r85_.pres_n].n = lnv_gpu_swapchain_present_count(sc);
        g_r85_.pres[g_r85_.pres_n++].t = lnv_time_now_ns();
    }
}

#if defined(LNV_TEST_APP_SDL3)
static void r85_on_wait_(int64_t timeout_ns)
{
    if (g_r85_.owed && timeout_ns < 0) {
        g_r85_.saw_infinite_sleep_while_owed = true;
    }
}

#endif

static void r85_present_cb_order_(const LnvPresentInfo *info, void *user)
{
    LNV_UNUSED(user);
    if (g_r85_.cb_calls < 64u) g_r85_.cb_order[g_r85_.cb_calls] = info->frame_number;
    g_r85_.cb_calls++;
}

#if defined(LNV_TEST_APP_SDL3)
static void r85_present_cb_rearm_(const LnvPresentInfo *info, void *user)
{
    LNV_UNUSED(user);
    if (g_r85_.cb_calls < 64u) g_r85_.cb_order[g_r85_.cb_calls] = info->frame_number;
    g_r85_.cb_calls++;
    if (g_r85_.cb_win != NULL) {
        lnv_window_request_frame(g_r85_.cb_win);
        g_r85_.owed = true;
    }
}

typedef struct R85Win_ {
    LnvAtomicU32 frames;
    int role; /* 1 = A (re-arming), 2 = B (slow 12 ms) */
} R85Win_;

static bool r85_frame_ts_(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    R85Win_ *ws = (R85Win_ *)fr->window_user;
    int64_t now = lnv_time_now_ns();
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
    LNV_UNUSED(user);
    LNV_UNUSED(app);
    memset(&att, 0, sizeof(att));
    att.texture = fr->target;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(fr->cmd, &rp);
    lnv_gpu_cmd_end_render_pass(fr->cmd);
    if (ws != NULL) {
        (void)lnv_atomic_fetch_add_u32(&ws->frames, 1u, LNV_ORDER_RELEASE);
        if (ws->role == 1) {
            if (g_r85_.owed) g_r85_.owed = false;
            if (g_r85_.last_frame_ns > 0) {
                int64_t g = now - g_r85_.last_frame_ns;
                if (g > g_r85_.max_gap_ns) g_r85_.max_gap_ns = g;
            }
            g_r85_.last_frame_ns = now;
        } else if (ws->role == 2) {
            lnv_sleep_ns(12 * LNV_NS_PER_MS);
        }
    }
    return false;
}

typedef struct R85CapCtx_ {
    LnvWindow *w;
    uint32_t storm_frames;
    int64_t switch_time_ns;
    int64_t first_after_ns;
    int64_t max_anim_gap_ns;
    int64_t prev_anim_ns;
    bool switched;
} R85CapCtx_;

static bool r85_cap_frame_(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    R85CapCtx_ *c = (R85CapCtx_ *)user;
    int64_t now = lnv_time_now_ns();
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
    LNV_UNUSED(app);
    memset(&att, 0, sizeof(att));
    att.texture = fr->target;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(fr->cmd, &rp);
    lnv_gpu_cmd_end_render_pass(fr->cmd);
    if (!c->switched) {
        c->storm_frames++;
    } else {
        if (c->first_after_ns == 0) {
            c->first_after_ns = now;
            c->prev_anim_ns = now;
        } else {
            int64_t gap = now - c->prev_anim_ns;
            if (gap > c->max_anim_gap_ns) c->max_anim_gap_ns = gap;
            c->prev_anim_ns = now;
        }
    }
    return false;
}

static SDL_WindowID r85_sdl_id_(int idx)
{
    int n = 0;
    SDL_Window **l = SDL_GetWindows(&n);
    SDL_WindowID id = (l != NULL && idx < n) ? SDL_GetWindowID(l[idx]) : 0;
    SDL_free(l);
    return id;
}

static void r85_push_motion_(SDL_WindowID id, float x, float y)
{
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.windowID = id;
    e.motion.x = x;
    e.motion.y = y;
    e.motion.timestamp = SDL_GetTicksNS();
    (void)SDL_PushEvent(&e);
}

static bool r85_cap_event_(void *user, LnvApp *app, const LnvEvent *ev)
{
    R85CapCtx_ *c = (R85CapCtx_ *)user;
    LNV_UNUSED(app);
    if (ev->type == LNV_EVENT_POINTER_MOVE && !c->switched && c->w != NULL) {
        lnv_window_request_frame(c->w);
        return true;
    }
    return false;
}

static bool r85_pre_sleep_event_(void *user, LnvApp *app, const LnvEvent *ev)
{
    LNV_UNUSED(user);
    LNV_UNUSED(app);
    if (ev->type == LNV_EVENT_POINTER_MOVE && g_r85_.win_b != NULL) {
        lnv_window_request_frame(g_r85_.win_b);
        return true;
    }
    return false;
}

#endif /* LNV_TEST_APP_SDL3 */

/* LnvAppDesc::app_id reaches the desktop; without it, that of the single instance. */
static void test_app_id_of_the_app(void)
{
#if defined(LNV_TEST_APP_SDL3)
    static const struct { const char *app, *instance, *want; } cases[] = {
        {"org.example.lnv-app", NULL, "org.example.lnv-app"}, {NULL, "org.example.lnv-inst", "org.example.lnv-inst"},
        {"org.example.lnv-app", "org.example.lnv-inst", "org.example.lnv-app"}, {NULL, NULL, NULL},
    };
    LnvContext *ctx = NULL;
    size_t i;
    wd_begin_("conformance.app.app_id");
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    for (i = 0u; i < LNV_ARRAY_COUNT(cases); ++i) {
        LnvAppDesc ad = lnv_app_desc_default();
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
        LnvApp *app = NULL;
        const char *id;
        LNV_CHECK(ad.app_id == NULL);
        gd.flags = LNV_GPU_DEVICE_SOFTWARE;
        ad.gpu = &gd;
        ad.app_id = cases[i].app;
        sd.app_id = cases[i].instance;
        if (sd.app_id != NULL) ad.single_instance = &sd;
        if (lnv_app_create(ctx, &ad, &app) != LNV_OK) {
            printf("  SKIP: %s\n", lnv_context_last_error(ctx));
            break;
        }
        id = SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_IDENTIFIER_STRING);
        LNV_CHECK(cases[i].want == NULL ? id == NULL : id != NULL && strcmp(id, cases[i].want) == 0);
        lnv_app_destroy(app);
        app = NULL;
        ad.app_id = "not an id";
        LNV_CHECK_EQ_INT(lnv_app_create(ctx, &ad, &app), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(app == NULL);
        ad.size = (uint32_t)LNV_SIZE_THROUGH(LnvAppDesc, single_instance);   /* an older program: the field is not there */
        LNV_CHECK_OK(lnv_app_create(ctx, &ad, &app));
        lnv_app_destroy(app);
    }
    lnv_context_destroy(ctx);
    wd_end_();
#endif
}

static void test_frame_rate_cap_event_storm_no_stall(void)
{
#if defined(LNV_TEST_APP_SDL3)
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvWindow *w = NULL;
    R85CapCtx_ c;
    SDL_WindowID sid;
    int64_t t0, switch_ns, end_ns, next_ns;
    int step = 0;

    wd_begin_("conformance.app.frame_rate_cap_event_storm_no_stall");
    memset(&c, 0, sizeof(c));
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    ad.app_name = "r85 cap storm";
    ad.gpu = &gd;
    ad.prefs_flags = LNV_APP_PREFS_NO_AUTO_REDUCED_MOTION;
    ad.callbacks.frame = r85_cap_frame_;
    ad.callbacks.event = r85_cap_event_;
    ad.callbacks.user = &c;
    if (lnv_app_create(ctx, &ad, &app) != LNV_OK) {
        lnv_context_destroy(ctx);
        wd_end_();
        return;
    }
    wd_set_app_(app);
    wd.title = "r85 cap";
    wd.width = 160;
    wd.height = 120;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.frame_rate_cap_mode = LNV_FRAME_RATE_CAP_FIXED;
    wd.frame_rate_cap_fps = 30.0f;
    LNV_REQUIRE(lnv_window_create(app, &wd, &w) == LNV_OK && w != NULL);
    c.w = w;
    sid = r85_sdl_id_(0);
    LNV_REQUIRE(sid != 0);

    /* Settle startup frames. */
    t0 = lnv_time_now_ns();
    while (lnv_time_now_ns() - t0 < 250 * LNV_NS_PER_MS) {
        LNV_CHECK_OK(lnv_app_poll(app, NULL));
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }
    c.storm_frames = 0u;

    /* Inject mouse-move events every 8 ms for 1 s on an idle 30 fps capped ON_DEMAND window. */
    t0 = lnv_time_now_ns();
    switch_ns = t0 + 1000 * LNV_NS_PER_MS;
    end_ns = switch_ns + 600 * LNV_NS_PER_MS;
    next_ns = t0;
    while (lnv_time_now_ns() < switch_ns) {
        int64_t now = lnv_time_now_ns();
        if (now >= next_ns) {
            r85_push_motion_(sid, (float)(10 + (step % 120)), (float)(20 + ((step / 5) % 80)));
            step++;
            next_ns += 8 * LNV_NS_PER_MS;
        }
        LNV_CHECK_OK(lnv_app_poll(app, NULL));
        lnv_sleep_ns(1 * LNV_NS_PER_MS);
    }

    /* Switch to CONTINUOUS animation and run for 600 ms. */
    c.switched = true;
    c.switch_time_ns = lnv_time_now_ns();
    lnv_window_set_frame_mode(w, LNV_FRAME_CONTINUOUS);
    while (lnv_time_now_ns() < end_ns) {
        LNV_CHECK_OK(lnv_app_poll(app, NULL));
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }

    printf("  r85_cap_storm: during=%u (cap<=32) first_after=%.1fms max_gap=%.1fms\n",
           (unsigned)c.storm_frames,
           c.first_after_ns > 0 ? (double)(c.first_after_ns - c.switch_time_ns) / 1e6 : -1.0,
           (double)c.max_anim_gap_ns / 1e6);
    LNV_CHECK(c.storm_frames <= 32u);
    LNV_CHECK(c.first_after_ns > 0 && (c.first_after_ns - c.switch_time_ns) <= 100 * LNV_NS_PER_MS);
    LNV_CHECK(c.max_anim_gap_ns <= 100 * LNV_NS_PER_MS);

    lnv_window_destroy(w);
    wd_set_app_(NULL);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
    wd_end_();
#else
    printf("  skipped: requires SDL3\n");
#endif
}

static void test_frame_rate_cap_busy_acquire_no_skip(void)
{
    AppFx f;
    WinState ws;
    LnvWindow *w = NULL;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvAppPresentHooksForTest_ hooks;
    int64_t t0, elapsed = -1;
    uint32_t f0;
    memset(&ws, 0, sizeof(ws));
    memset(&g_r85_, 0, sizeof(g_r85_));
    memset(&hooks, 0, sizeof(hooks));
    hooks.acquire_swapchain = r85_acquire_;
    wd_begin_("conformance.app.frame_rate_cap_busy_acquire_no_skip");
    FX_INIT(&f);

    wd.title = "r85 busy";
    wd.width = 160;
    wd.height = 120;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.user = &ws;
    wd.frame_rate_cap_mode = LNV_FRAME_RATE_CAP_FIXED;
    wd.frame_rate_cap_fps = 2.0f;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &w) == LNV_OK && w != NULL);
    settle(&f, &ws);
    lnv_sleep_ns(600 * LNV_NS_PER_MS);
    f0 = ws.frames;

    g_r85_.busy_left = 1;
    lnv_app_set_present_hooks_for_test_(&hooks);
    t0 = lnv_time_now_ns();
    while (lnv_time_now_ns() - t0 < 800 * LNV_NS_PER_MS) {
        lnv_window_request_frame(w);
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
        if (ws.frames > f0) {
            elapsed = lnv_time_now_ns() - t0;
            break;
        }
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }
    lnv_app_set_present_hooks_for_test_(NULL);
    printf("  r85_busy_acquire: first_frame=%.1fms (cap period 500ms)\n", (double)elapsed / 1e6);
    LNV_CHECK(elapsed >= 0 && elapsed <= 150 * LNV_NS_PER_MS);

    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}

#if defined(LNV_TEST_APP_SDL3)
typedef struct R85PreSleepCtx_ {
    LnvApp *app;
    SDL_WindowID sid_b;
    R85Win_ *wa;
    int64_t delay_ns;
    int64_t before_ns;
} R85PreSleepCtx_;

static void r85_pre_sleep_thread_(void *user)
{
    R85PreSleepCtx_ *c = (R85PreSleepCtx_ *)user;
    uint32_t f0;
    int64_t t_target;
    lnv_sleep_ns(200 * LNV_NS_PER_MS);
    f0 = lnv_atomic_load_u32(&c->wa->frames, LNV_ORDER_ACQUIRE);
    while (lnv_atomic_load_u32(&c->wa->frames, LNV_ORDER_ACQUIRE) == f0) lnv_sleep_ns(200000);
    t_target = lnv_time_now_ns() + c->delay_ns - c->before_ns;
    while (lnv_time_now_ns() < t_target) lnv_sleep_ns(200000);
    r85_push_motion_(c->sid_b, 20.0f, 20.0f);
    lnv_sleep_ns(1200 * LNV_NS_PER_MS);
    lnv_app_quit(c->app);
}

#endif /* LNV_TEST_APP_SDL3 */

static void test_present_cb_pre_sleep_no_infinite_wait(void)
{
#if defined(LNV_TEST_APP_SDL3)
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvWindow *wa = NULL, *wb = NULL;
    R85Win_ sa, sb;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvAppPresentHooksForTest_ hooks;
    R85PreSleepCtx_ tc;
    LnvThread *th = NULL;

    wd_begin_("conformance.app.present_cb_pre_sleep_no_infinite_wait");
    memset(&sa, 0, sizeof(sa));
    memset(&sb, 0, sizeof(sb));
    memset(&g_r85_, 0, sizeof(g_r85_));
    memset(&hooks, 0, sizeof(hooks));
    g_r85_.fb_delay_ns = 50 * LNV_NS_PER_MS;
    hooks.set_feedback = r85_set_fb_;
    hooks.poll_feedback = r85_poll_fb_;
    hooks.on_present = r85_on_present_;
    hooks.on_wait_event = r85_on_wait_;
    sa.role = 1;
    sb.role = 2;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    ad.app_name = "r85 pre sleep";
    ad.gpu = &gd;
    ad.callbacks.frame = r85_frame_ts_;
    ad.callbacks.event = r85_pre_sleep_event_;
    if (lnv_app_create(ctx, &ad, &app) != LNV_OK) {
        lnv_context_destroy(ctx);
        wd_end_();
        return;
    }
    wd_set_app_(app);
    lnv_app_set_present_hooks_for_test_(&hooks);

    wd.title = "r85 A";
    wd.width = 160;
    wd.height = 120;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.user = &sa;
    LNV_REQUIRE(lnv_window_create(app, &wd, &wa) == LNV_OK && wa != NULL);
    wd.title = "r85 B";
    wd.user = &sb;
    LNV_REQUIRE(lnv_window_create(app, &wd, &wb) == LNV_OK && wb != NULL);
    g_r85_.cb_win = wa;
    g_r85_.win_b = wb;

    {
        int64_t t0 = lnv_time_now_ns();
        while (lnv_time_now_ns() - t0 < 150 * LNV_NS_PER_MS) {
            LNV_CHECK_OK(lnv_app_poll(app, NULL));
            lnv_sleep_ns(2 * LNV_NS_PER_MS);
        }
    }
    lnv_atomic_store_u32(&sa.frames, 0u, LNV_ORDER_RELEASE);
    g_r85_.last_frame_ns = 0;
    g_r85_.max_gap_ns = 0;
    g_r85_.saw_infinite_sleep_while_owed = false;

    LNV_CHECK_OK(lnv_window_set_present_callback(wa, r85_present_cb_rearm_, NULL));
    lnv_window_request_frame(wa);
    tc.app = app;
    tc.sid_b = r85_sdl_id_(1);
    tc.wa = &sa;
    tc.delay_ns = g_r85_.fb_delay_ns;
    tc.before_ns = 6 * LNV_NS_PER_MS;
    LNV_REQUIRE(lnv_thread_create(NULL, r85_pre_sleep_thread_, &tc, "r85pre", &th) == LNV_OK);
    LNV_CHECK_OK(lnv_app_run(app));
    lnv_thread_join(th);

    printf("  r85_pre_sleep: A frames=%u max_gap=%.1fms inf_sleep_owed=%d\n",
           (unsigned)lnv_atomic_load_u32(&sa.frames, LNV_ORDER_ACQUIRE),
           (double)g_r85_.max_gap_ns / 1e6,
           g_r85_.saw_infinite_sleep_while_owed ? 1 : 0);
    LNV_CHECK(!g_r85_.saw_infinite_sleep_while_owed);
    LNV_CHECK(g_r85_.max_gap_ns <= 500 * LNV_NS_PER_MS);

    (void)lnv_window_set_present_callback(wa, NULL, NULL);
    lnv_app_set_present_hooks_for_test_(NULL);
    lnv_window_destroy(wa);
    lnv_window_destroy(wb);
    wd_set_app_(NULL);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
    wd_end_();
#else
    printf("  skipped: requires SDL3\n");
#endif
}

static void test_present_cb_order_after_loss_fallback(void)
{
    AppFx f;
    WinState ws;
    LnvWindow *w = NULL;
    LnvAppPresentHooksForTest_ hooks;
    uint32_t i;
    int64_t t0;
    memset(&ws, 0, sizeof(ws));
    memset(&g_r85_, 0, sizeof(g_r85_));
    memset(&hooks, 0, sizeof(hooks));
    g_r85_.fb_delay_ns = 100000 * LNV_NS_PER_MS; /* feedback never arrives; relies on deadline */
    hooks.set_feedback = r85_set_fb_;
    hooks.poll_feedback = r85_poll_fb_;
    hooks.on_present = r85_on_present_;

    wd_begin_("conformance.app.present_cb_order_after_loss_fallback");
    FX_INIT(&f);
    lnv_app_set_present_hooks_for_test_(&hooks);
    w = mk_window(&f, &ws, LNV_FRAME_ON_DEMAND, 160, 120, 0);
    LNV_REQUIRE(w != NULL);
    settle(&f, &ws);
    LNV_CHECK_OK(lnv_window_set_present_callback(w, r85_present_cb_order_, NULL));

    for (i = 0u; i < 2u; ++i) {
        lnv_window_request_frame(w);
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    }
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(lnv_app_device(f.app)));
    g_r85_.refuse_fb = true;
    for (i = 0u; i < 3u; ++i) {
        lnv_window_request_frame(w);
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    }
    t0 = lnv_time_now_ns();
    while (lnv_time_now_ns() - t0 < 250 * LNV_NS_PER_MS) {
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }
    printf("  r85_loss_order: calls=%u order=", (unsigned)g_r85_.cb_calls);
    for (i = 0u; i < g_r85_.cb_calls && i < 16u; ++i) {
        printf(" %llu", (unsigned long long)g_r85_.cb_order[i]);
    }
    printf("\n");
    LNV_CHECK_EQ_U64(g_r85_.cb_calls, 5u);
    for (i = 1u; i < g_r85_.cb_calls && i < 64u; ++i) {
        LNV_CHECK(g_r85_.cb_order[i] > g_r85_.cb_order[i - 1u]);
    }

    lnv_app_set_present_hooks_for_test_(NULL);
    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}

static void test_app_single_instance_bad_theme_options_releases(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvBuiltinThemeOptions opts = lnv_builtin_theme_options_default();
    LnvApp *app = NULL;
    LnvSingleInstance *si = NULL;
    bool is_primary = false;
    char app_id[64];

    (void)snprintf(app_id, sizeof(app_id), "com.lunivect.test.r85_7.%lld", (long long)lnv_time_now_ns());
    sd.app_id = app_id;
    opts.size = 4u; /* intentionally too small */
    ad.app_name = "r85 bad theme";
    ad.single_instance = &sd;
    ad.theme_options = &opts;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_app_create(ctx, &ad, &app), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(app == NULL);

    /* Must not still hold the single-instance lock after a parameter validation failure. */
    LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd, &si, &is_primary));
    LNV_CHECK(is_primary);
    lnv_single_instance_destroy(si);
    lnv_context_destroy(ctx);
}

/* KI-377: non-BUSY, non-DEVICE_LOST acquire failures back off 16 ms -> 1 s, log the same error only
 * while the interval grows, and reset immediately on success, resize, re-show, or recovery. */
typedef struct AcquireBackoffFx_ {
    TestBackend tb;
    LnvPlatformBackendIface be;
    const LnvPlatformBackendIface *real;
    LnvResult fail_err;
    uint32_t wins;
    uint32_t attempts;
    uint32_t frames;
    uint32_t err_logs;
    int64_t t0_ns;
    int64_t max_wait_ns;
    int64_t run_limit_ns;
} AcquireBackoffFx_;

static AcquireBackoffFx_ g_ki377_;

static void ki377_log_(void *user, const LnvLogRecord *rec)
{
    AcquireBackoffFx_ *f = (AcquireBackoffFx_ *)user;
    if (rec->level >= LNV_LOG_ERROR && rec->message != NULL &&
        strstr(rec->message, "acquire") != NULL) {
        f->err_logs++;
    }
}

static LnvResult ki377_window_create_(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc)
{
    LnvPlatformWindowDesc d = *desc;
    d.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    d.host_surface.window = (void *)(uintptr_t)(0x7701u + g_ki377_.wins++);
    d.host_scale = 1.0f;
    d.min_width = d.min_height = 0;
    d.parent = NULL;
    d.flags &= LNV_PLATFORM_WINDOW_HIDDEN | LNV_PLATFORM_WINDOW_RESIZABLE;
    return g_ki377_.real->window_create(p, w, &d);
}

static LnvResult ki377_create_platform_(LnvContext *ctx, const LnvPlatformDesc *desc, LnvPlatform **out)
{
    LnvPlatformDesc d = *desc;
    LnvResult r;
    d.backend = LNV_PLATFORM_BACKEND_HOST;
    r = lnv_platform_create(ctx, &d, out);
    if (r != LNV_OK) return r;
    g_ki377_.real = (*out)->be;
    g_ki377_.be = *g_ki377_.real;
    g_ki377_.be.window_create = ki377_window_create_;
    (*out)->be = &g_ki377_.be;
    return LNV_OK;
}

static LnvResult ki377_create_device_(LnvContext *ctx, const LnvGpuDeviceDesc *desc, LnvGpuDevice **out)
{
    LNV_UNUSED(desc);
    return lnv_gpu_device_create_custom(ctx, NULL, &g_ki377_.tb.iface, &g_ki377_.tb, out);
}

static LnvResult ki377_acquire_(LnvGpuSwapchain *sc, LnvGpuTexture *out_tex)
{
    g_ki377_.attempts++;
    if (g_ki377_.fail_err != LNV_OK) return g_ki377_.fail_err;
    return lnv_gpu_swapchain_acquire(sc, out_tex);
}

static void ki377_on_wait_(int64_t timeout_ns)
{
    if (timeout_ns > g_ki377_.max_wait_ns) g_ki377_.max_wait_ns = timeout_ns;
}

static bool ki377_frame_(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    LNV_UNUSED(user);
    LNV_UNUSED(app);
    LNV_UNUSED(fr);
    g_ki377_.frames++;
    return false;
}

static void ki377_timer_(LnvApp *app, int64_t now_ns, void *user)
{
    LNV_UNUSED(user);
    if (now_ns - g_ki377_.t0_ns >= g_ki377_.run_limit_ns || g_ki377_.attempts > 200u) {
        lnv_app_quit(app);
    }
}

static void test_app_acquire_backoff(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvLogSink sink = lnv_log_sink_init();
    LnvContext *ctx = NULL;
    LnvAppDesc ad = lnv_app_desc_default();
    LnvApp *app = NULL;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *w = NULL;
    LnvAppPresentHooksForTest_ hooks;
    LnvEvent ev;
    uint32_t before_attempts, before_frames, before_logs;
    uint32_t wid;

    memset(&g_ki377_, 0, sizeof(g_ki377_));
    memset(&hooks, 0, sizeof(hooks));
    tb_init(&g_ki377_.tb, false);
#if defined(__APPLE__)
    g_ki377_.tb.caps.shader_format = LNV_GPU_SHADER_MSL;
#endif
    sink.write = ki377_log_;
    sink.user = &g_ki377_;
    sink.min_level = LNV_LOG_WARN;
    cd.log = &sink;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    hooks.create_platform = ki377_create_platform_;
    hooks.create_device = ki377_create_device_;
    hooks.acquire_swapchain = ki377_acquire_;
    hooks.on_wait_event = ki377_on_wait_;
    lnv_app_set_present_hooks_for_test_(&hooks);

    ad.app_name = "ki377 backoff";
    ad.callbacks.frame = ki377_frame_;
    LNV_REQUIRE(lnv_app_create(ctx, &ad, &app) == LNV_OK);

    wd.title = "ki377";
    wd.width = 160;
    wd.height = 120;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    LNV_REQUIRE(lnv_window_create(app, &wd, &w) == LNV_OK);
    wid = lnv_platform_window_id(lnv_window_platform(w));

    /* Baseline healthy frame creates swapchain and draws once. */
    LNV_CHECK_OK(lnv_app_poll(app, NULL));
    LNV_CHECK_EQ_U64(g_ki377_.attempts, 1u);
    LNV_CHECK_EQ_U64(g_ki377_.frames, 1u);
    LNV_CHECK_EQ_U64(g_ki377_.err_logs, 0u);

    /* 1. Continuous acquire failure over ~2.2 s: 16->32->64->128->256->512->1000->1000 ms
     *    => ~7-9 retries in 2.2 s (not a CPU spin), same error logged at most 7 times (only while growing). */
    g_ki377_.attempts = 0u;
    g_ki377_.err_logs = 0u;
    g_ki377_.max_wait_ns = 0;
    g_ki377_.fail_err = LNV_ERR_OUT_OF_MEMORY;
    g_ki377_.run_limit_ns = 2200 * LNV_NS_PER_MS;
    g_ki377_.t0_ns = lnv_time_now_ns();
    lnv_window_request_frame(w);
    LNV_CHECK_OK(lnv_app_set_timer(app, 250 * LNV_NS_PER_MS, ki377_timer_, NULL));
    LNV_CHECK_OK(lnv_app_run(app));
    LNV_CHECK_OK(lnv_app_set_timer(app, 0, NULL, NULL));

    printf("  ki377 2.2s: attempts=%u logs=%u max_wait=%.1fms\n",
           (unsigned)g_ki377_.attempts, (unsigned)g_ki377_.err_logs,
           (double)g_ki377_.max_wait_ns / 1e6);
    LNV_CHECK(g_ki377_.attempts >= 6u && g_ki377_.attempts <= 11u);
    LNV_CHECK(g_ki377_.err_logs >= 6u && g_ki377_.err_logs <= 7u);
    LNV_CHECK(g_ki377_.attempts > g_ki377_.err_logs || g_ki377_.attempts <= 7u);
    LNV_CHECK(g_ki377_.max_wait_ns >= 150 * LNV_NS_PER_MS);

    /* Calling request_frame while in 1 s backoff must not bypass the backoff. */
    before_attempts = g_ki377_.attempts;
    lnv_window_request_frame(w);
    LNV_CHECK_OK(lnv_app_poll(app, NULL));
    LNV_CHECK_EQ_U64(g_ki377_.attempts, before_attempts);

    /* 2. Window resize resets backoff and retries immediately in the next poll. */
    g_ki377_.fail_err = LNV_OK;
    before_attempts = g_ki377_.attempts;
    before_frames = g_ki377_.frames;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_RESIZED;
    ev.window_id = wid;
    ev.u.window.width = 200;
    ev.u.window.height = 140;
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(app), &ev));
    LNV_CHECK_OK(lnv_app_poll(app, NULL));
    LNV_CHECK_EQ_U64(g_ki377_.attempts, before_attempts + 1u);
    LNV_CHECK_EQ_U64(g_ki377_.frames, before_frames + 1u);

    /* 3. After success, backoff starts fresh at 16 ms; re-show also resets immediately. */
    g_ki377_.fail_err = LNV_ERR_OUT_OF_MEMORY;
    before_logs = g_ki377_.err_logs;
    lnv_window_request_frame(w);
    LNV_CHECK_OK(lnv_app_poll(app, NULL));
    LNV_CHECK_EQ_U64(g_ki377_.err_logs, before_logs + 1u);
    before_attempts = g_ki377_.attempts;
    LNV_CHECK_OK(lnv_app_poll(app, NULL)); /* still inside 16 ms window */
    LNV_CHECK_EQ_U64(g_ki377_.attempts, before_attempts);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_SHOWN;
    ev.window_id = wid;
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(app), &ev));
    g_ki377_.fail_err = LNV_ERR_IO; /* different error code also logs */
    before_logs = g_ki377_.err_logs;
    LNV_CHECK_OK(lnv_app_poll(app, NULL));
    LNV_CHECK_EQ_U64(g_ki377_.attempts, before_attempts + 1u);
    LNV_CHECK_EQ_U64(g_ki377_.err_logs, before_logs + 1u);

    /* 4. Device loss recovery resets an active backoff immediately (no waiting out the backoff). */
    g_ki377_.fail_err = LNV_OK;
    {
        LnvWindow *w2 = NULL;
        LNV_REQUIRE(lnv_window_create(app, &wd, &w2) == LNV_OK);
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(lnv_app_device(app)));
        /* w is still inside its 16 ms backoff from step 3; w2's healthy frame triggers loss + recovery. */
        before_frames = g_ki377_.frames;
        LNV_CHECK_OK(lnv_app_poll(app, NULL));
        LNV_CHECK(g_ki377_.frames >= before_frames + 2u); /* both w and w2 drew immediately after recovery */
        lnv_window_destroy(w2);
    }

    lnv_app_set_present_hooks_for_test_(NULL);
    lnv_window_destroy(w);
    lnv_app_destroy(app);
    tb_free(&g_ki377_.tb);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(app) = {
    {"app.args", test_app_args},
    {"app.single_instance_secondary_exits", test_app_single_instance_secondary_exits},
    {"app.single_instance_bad_theme_options_releases", test_app_single_instance_bad_theme_options_releases},
    {"app.args.theme_options_ptr_versioning", test_app_theme_options_ptr_versioning},
    {"app.args.floating_placement_mixed_dpi_and_clamp", test_floating_placement_mixed_dpi_and_clamp},
    {"app.args.floating_placement_oversized_clamp", test_floating_placement_oversized_clamp},
    {"app.args.floating_apply_geometry_dpi_drift_and_retry", test_floating_apply_geometry_dpi_drift_and_retry},
    {"app.args.drag_start_cancels_button_press", test_drag_start_cancels_button_press},
    {"app.oom.create_theme", test_app_create_oom_theme},
    {"app.oom.create_with_name", test_app_create_fails_with_name},
    {"app.oom.stats_memory", test_app_stats_memory},
    {"app.oom.acquire_backoff", test_app_acquire_backoff},
    {"conformance.app.modes_requests_animation", test_modes_requests_animation},
    {"conformance.app.resize_follows", test_resize_follows},
    {"conformance.app.destroy_in_callbacks", test_destroy_in_callbacks},
    {"conformance.app.close_and_quit", test_close_and_quit},
    {"conformance.app.idle_sleeps", test_idle_sleeps},
    {"conformance.app.frame_stats", test_frame_stats},
#if defined(LNV_TEST_APP_SDL3)
    {"conformance.app.live_resize", test_live_resize},
    {"conformance.app.live_resize_vulkan", test_live_resize_vulkan},
    {"conformance.app.window_background", test_window_background},
    {"conformance.app.enable_drag_drop", test_enable_drag_drop},
    {"conformance.app.drop_from_other_programs", test_drop_from_other_programs},
    {"conformance.app.date_language", test_date_language},
    {"conformance.app.date_language_destroy_no_leak", test_date_language_destroy_no_leak},
#endif
    {"conformance.app.device_loss", test_device_loss},
    {"conformance.app.ui_input_layout_and_chrome", test_ui_input_layout_and_chrome},
    {"conformance.app.ui_idle_deadline_and_wake", test_ui_idle_deadline_and_wake},
    {"conformance.app.ui_frame_overlay", test_ui_frame_overlay},
    {"conformance.app.set_theme_oom", test_set_theme_oom},
    {"conformance.app.update_oom_still_draws", test_update_oom_still_draws},
    {"conformance.app.window_create_oom", test_window_create_oom},
    {"conformance.app.dock_space_floating_window_lifecycle", test_dock_space_floating_window_lifecycle},
    {"conformance.app.dock_space_floating_direct_ui_callback_destroy_owner", test_dock_space_floating_direct_ui_callback_destroy_owner},
    {"conformance.app.dock_space_floating_owner_close_hide_restore", test_dock_space_floating_owner_close_hide_restore},
    {"conformance.app.floating_hide_show_failure_state", test_dock_space_floating_hide_show_failure},
    {"conformance.app.dock_space_direct_ui_cb_reentrancy_and_run_exit", test_dock_space_direct_ui_cb_reentrancy_and_run_exit},
    {"conformance.app.dock_space_floating_load_layout_and_position", test_dock_space_floating_load_layout_and_position},
    {"conformance.app.cross_window_ime_focus_recovery", test_cross_window_ime_focus_recovery},
    {"conformance.app.native_text_input_stale_between_enqueue_and_update",
     test_native_text_input_stale_between_enqueue_and_update},
    {"conformance.app.follow_system_rtl_and_locale_changed",
     test_follow_system_rtl_and_locale_changed},
    {"conformance.app.system_prefs_auto_follow_and_opt_out",
     test_system_prefs_auto_follow_and_opt_out},
    {"conformance.app.mobile_back_routing_ownership_lock",
     test_mobile_back_routing_ownership_lock},
    {"conformance.app.popup_no_per_frame_caps_ex",
     test_popup_no_per_frame_caps_ex},
    {"conformance.app.app_menu_focus_scoped_routing",
     test_app_menu_focus_scoped_routing},
    {"conformance.app.startup_no_error_logs",
     test_startup_no_error_logs},
    {"conformance.app.deferred_swapchain_retire_acks_after_destroy",
     test_deferred_swapchain_retire_acks_after_destroy},
    {"conformance.app.terminating_exits_loop",
     test_terminating_exits_loop},
    {"conformance.app.window_create_fail_after_sc_acks_safely",
     test_window_create_fail_after_sc_acks_safely},
    {"conformance.app.theme_options_ptr_versioning",
     test_conformance_app_theme_options_ptr_versioning},
    {"app.args.frame_rate_cap_virtual_clock",
     test_frame_rate_cap_virtual_clock},
    {"app.args.frame_rate_cap_toggle_monotonic_ui_time",
     test_frame_rate_cap_toggle_monotonic_ui_time},
    {"conformance.app.frame_rate_cap_api_and_behavior",
     test_frame_rate_cap_api_and_behavior},
    {"conformance.app.frame_rate_cap_ui_no_spin",
     test_frame_rate_cap_ui_no_spin},
    {"conformance.app.frame_rate_cap_main_capped_aux_uncapped",
     test_frame_rate_cap_main_capped_aux_uncapped},
    {"app.args.present_callback_layout_and_queue",
     test_present_callback_layout_and_queue},
    {"conformance.app.present_callback_api_and_reentrancy",
     test_present_callback_api_and_reentrancy},
    {"conformance.app.app_id", test_app_id_of_the_app},
    {"conformance.app.frame_rate_cap_event_storm_no_stall",
     test_frame_rate_cap_event_storm_no_stall},
    {"conformance.app.frame_rate_cap_busy_acquire_no_skip",
     test_frame_rate_cap_busy_acquire_no_skip},
    {"conformance.app.present_cb_pre_sleep_no_infinite_wait",
     test_present_cb_pre_sleep_no_infinite_wait},
    {"conformance.app.present_cb_order_after_loss_fallback",
     test_present_cb_order_after_loss_fallback},
#if defined(_WIN32)
    {"app.args.dxgi_present_feedback_math",
     test_dxgi_present_feedback_math},
    {"conformance.app.dxgi_present_feedback",
     test_dxgi_present_feedback},
#endif
};
LNV_TEST_SUITE_COUNT(app);
