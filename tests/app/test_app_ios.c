/*
 * Tests: what lnv_ios_main does with the application (T7-IOS-01, RFC-0025 sections 3.1.2, 3.2 and 8.4), without iOS: the three functions
 * that UIKit's side calls, on the host backend with the window of a phone and the simulated GPU of tests/gpu. No window opens.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

#include "app_internal.h"
#include "app_ios.h"
#include "../platform/mobile_system.h"
#include "../platform/mobile_window.h"
#include "../gpu/test_backend.h"

#include <string.h>

typedef struct AiFx_ {
    LnvContext *ctx;
    LnvLogSink sink;
    char log[2048];
    size_t log_len;
    TestBackend tb;
    LnvPlatformBackendIface be;
    const LnvPlatformBackendIface *host;
    LnvPlatform *platform;
    LnvMobileShell_ shell;
    LnvWindow *w;
    uint32_t frames;
    uint32_t backgrounds;                /* WILL_ENTER_BACKGROUND that the application has seen */
    uint32_t stops;
    LnvApp *stopped;
    uint32_t ticks;                      /* calls of the timer */
    char said[16];                       /* p: pause, g: go on */
    bool takes_audio;                    /* the application handles the events itself */
    LnvResult made;                      /* what the init function returns */
    bool no_app;
    bool queue_full;                     /* what the swapchain says */
    uint32_t waits, long_waits;
    bool leaves_out;                     /* what the display does with the frames */
    bool no_target;                      /* the system has no drawable to give */
    int64_t acquire_ns;                  /* how long it lets us wait for one */
    uint32_t acquires;
    bool feedback, cannot_tell;
    uint32_t asked;                      /* how often it was turned on */
    uint64_t told;                       /* the last present that the display has spoken of */
    uint32_t left_out;
} AiFx_;

static AiFx_ ai_;

static void ai_log_(void *user, const LnvLogRecord *rec)
{
    AiFx_ *f = (AiFx_ *)user;
    if (f->log_len + rec->message_len + 2u > sizeof(f->log)) return;
    memcpy(f->log + f->log_len, rec->message, rec->message_len);
    f->log_len += rec->message_len;
    f->log[f->log_len++] = '\n';
    f->log[f->log_len] = '\0';
}

static LnvResult ai_window_create_(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc)
{
    LnvPlatformWindowDesc d = *desc;
    LnvResult r = lnv_mobile_can_open_(p, &ai_.shell, desc);
    if (r != LNV_OK) return r;
    d.host_surface.kind = LNV_NATIVE_SURFACE_UIKIT;
    d.host_surface.window = &ai_;
    r = ai_.host->window_create(p, w, &d);
    if (r == LNV_OK) lnv_mobile_attach_(p, &ai_.shell, w, lnv_time_now_ns());
    return r;
}

static LnvResult ai_window_show_(LnvPlatform *p, LnvPlatformWindow *w, bool show)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    return show ? LNV_OK : LNV_ERR_UNSUPPORTED;
}

static void ai_window_destroy_(LnvPlatform *p, LnvPlatformWindow *w)
{
    lnv_mobile_detach_(&ai_.shell);
    ai_.host->window_destroy(p, w);
}

static LnvResult ai_create_platform_(LnvContext *ctx, const LnvPlatformDesc *desc, LnvPlatform **out)
{
    LnvPlatformDesc d = *desc;
    LnvResult r;
    d.backend = LNV_PLATFORM_BACKEND_HOST;
    r = lnv_platform_create(ctx, &d, out);
    if (r != LNV_OK) return r;
    ai_.platform = *out;
    ai_.host = (*out)->be;
    ai_.be = *ai_.host;
    ai_.be.window_create = ai_window_create_;
    ai_.be.window_destroy = ai_window_destroy_;
    ai_.be.window_show = ai_window_show_;
    (*out)->be = &ai_.be;
    (*out)->kind = LNV_PLATFORM_BACKEND_IOS;
    return LNV_OK;
}

static LnvResult ai_create_device_(LnvContext *ctx, const LnvGpuDeviceDesc *desc, LnvGpuDevice **out)
{
    LNV_UNUSED(desc);
    return lnv_gpu_device_create_custom(ctx, NULL, &ai_.tb.iface, &ai_.tb, out);
}

static bool ai_frame_(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    LNV_UNUSED(app);
    LNV_UNUSED(fr);
    ((AiFx_ *)user)->frames++;
    return false;
}

static bool ai_event_(void *user, LnvApp *app, const LnvEvent *ev)
{
    LNV_UNUSED(app);
    if (ev->type == LNV_EVENT_WILL_ENTER_BACKGROUND) ((AiFx_ *)user)->backgrounds++;
    if (ev->type == LNV_EVENT_AUDIO_INTERRUPTION || ev->type == LNV_EVENT_AUDIO_ROUTE_CHANGED) return ((AiFx_ *)user)->takes_audio;
    return false;
}

static void ai_tick_(LnvApp *app, int64_t now_ns, void *user)
{
    AiFx_ *f = (AiFx_ *)user;
    LNV_CHECK(now_ns > 0);
    if (++f->ticks == 3u) LNV_CHECK_OK(lnv_app_set_timer(app, 0, NULL, NULL));        /* enough */
}

static void ai_suspend_(void *user, bool suspend)
{
    AiFx_ *f = (AiFx_ *)user;
    const size_t n = strlen(f->said);
    if (n + 1u < sizeof(f->said)) f->said[n] = suspend ? 'p' : 'g';
}

static LnvResult ai_make_(void *user, LnvApp **out_app)
{
    AiFx_ *f = (AiFx_ *)user;
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvResult r;
    if (f->made != LNV_OK || f->no_app) return f->made;
    ad.app_name = "phone";
    ad.callbacks.user = f;
    ad.callbacks.frame = ai_frame_;
    ad.callbacks.event = ai_event_;
    r = lnv_app_create(f->ctx, &ad, out_app);
    if (r != LNV_OK) return r;
    wd.title = "phone";
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    return lnv_window_create(*out_app, &wd, &f->w);
}

static void ai_stop_(void *user, LnvApp *app)
{
    AiFx_ *f = (AiFx_ *)user;
    f->stops++;
    f->stopped = app;
    lnv_app_destroy(app);
}

static bool ai_open_(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppPresentHooksForTest_ hooks;
    memset(&ai_, 0, sizeof(ai_));
    memset(&hooks, 0, sizeof(hooks));
    ai_.sink = lnv_log_sink_init();
    ai_.sink.write = ai_log_;
    ai_.sink.user = &ai_;
    ai_.sink.min_level = LNV_LOG_WARN;
    cd.log = &ai_.sink;
    if (lnv_context_create(&cd, &ai_.ctx) != LNV_OK) return false;
    tb_init(&ai_.tb, false);
#if defined(__APPLE__)
    ai_.tb.caps.shader_format = LNV_GPU_SHADER_MSL;
#endif
    ai_.shell.os = "iOS";
    lnv_mobile_set_metrics_(&ai_.shell, 1290, 2796, 3.0f);
    hooks.create_platform = ai_create_platform_;
    hooks.create_device = ai_create_device_;
    lnv_app_set_present_hooks_for_test_(&hooks);
    return true;
}

static void ai_close_(void)
{
    LNV_CHECK_EQ_U64(ai_.tb.live[LNV_GPU_OBJECT_TEXTURE], 0u);
    LNV_CHECK_EQ_U64(ai_.tb.use_after_free, 0u);
    tb_free(&ai_.tb);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ai_.ctx), 0u);
    lnv_context_destroy(ai_.ctx);
    lnv_app_set_present_hooks_for_test_(NULL);
}

static LnvAppIos_ ai_main_(LnvIosShutdownFn stop)
{
    LnvAppIos_ m;
    memset(&m, 0, sizeof(m));
    m.init_fn = ai_make_;
    m.shutdown_fn = stop;
    m.user = &ai_;
    return m;
}

static void test_app_ios_args(void)
{
    char *argv[1] = {NULL};
    LNV_CHECK_EQ_INT(lnv_ios_main(0, argv, NULL, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
#if !defined(LNV_PLATFORM_IOS)
    LNV_CHECK_EQ_INT(lnv_ios_main(0, argv, ai_make_, ai_stop_, &ai_), LNV_ERR_UNSUPPORTED);
#endif
}

/* It is drawn, then left alone until something happens, and not drawn at all while nobody can see it. */
static void test_app_ios_turns(void)
{
    LnvAppIos_ m;
    int64_t next = -1;
    float limit = -1.0f;
    uint32_t i, frames, submits;
    LnvEvent ev;
    LNV_REQUIRE(ai_open_());
    m = ai_main_(ai_stop_);
    LNV_REQUIRE(lnv_app_ios_start_(&m));
    LNV_REQUIRE(m.app != NULL);
    LNV_CHECK_EQ_INT(ai_.shell.window != NULL ? ai_.shell.window->width : 0, 430);

    for (i = 0u; i < 5u; ++i) LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK(ai_.frames >= 1u);
    LNV_CHECK_NEAR(limit, 0.0, 0.0);
    LNV_CHECK(next == INT64_MAX);
    frames = ai_.frames;
    for (i = 0u; i < 5u; ++i) LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK_EQ_U64(ai_.frames, frames);
    lnv_window_request_frame(ai_.w);
    LNV_CHECK_EQ_INT(lnv_app_next_look_(m.app, lnv_time_now_ns()), 0);
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK_EQ_U64(ai_.frames, frames + 1u);

    /* A window with a rate of its own is looked at when its next frame is due. */
    LNV_CHECK_OK(lnv_window_set_frame_rate_cap(ai_.w, LNV_FRAME_RATE_CAP_FIXED, 4.0f));
    lnv_window_set_frame_mode(ai_.w, LNV_FRAME_CONTINUOUS);
    for (i = 0u; i < 3u; ++i) LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK(next > lnv_time_now_ns() && next < lnv_time_now_ns() + 300 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(limit, 4.0, 0.01);
    LNV_CHECK_OK(lnv_window_set_frame_rate_cap(ai_.w, LNV_FRAME_RATE_CAP_NONE, 0.0f));
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK_EQ_INT(next, 0);
    LNV_CHECK_NEAR(limit, 0.0, 0.0);
    LNV_CHECK_OK(lnv_window_set_frame_rate_cap(ai_.w, LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY, 0.0f));
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK_NEAR(limit, 0.0, 0.0);
    LNV_CHECK_OK(lnv_window_set_frame_rate_cap(ai_.w, LNV_FRAME_RATE_CAP_NONE, 0.0f));

    /* The background: the application hears of it, the GPU gets nothing more. */
    lnv_mobile_background_(ai_.platform, &ai_.shell, lnv_time_now_ns());
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK_EQ_U64(ai_.backgrounds, 1u);
    LNV_CHECK(next == INT64_MAX);
    frames = ai_.frames;
    submits = ai_.tb.executes;
    lnv_window_request_frame(ai_.w);
    for (i = 0u; i < 5u; ++i) LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK_EQ_U64(ai_.frames, frames);
    LNV_CHECK_EQ_U64(ai_.tb.executes, submits);
    LNV_CHECK(next == INT64_MAX);
    lnv_mobile_foreground_(ai_.platform, &ai_.shell, lnv_time_now_ns());
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK(ai_.frames > frames);
    LNV_CHECK_EQ_INT(next, 0);

    /* Turned: the same turn that hears of the size draws it. */
    frames = ai_.frames;
    lnv_window_set_frame_mode(ai_.w, LNV_FRAME_ON_DEMAND);
    for (i = 0u; i < 3u; ++i) LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    frames = ai_.frames;
    lnv_mobile_configured_(ai_.platform, &ai_.shell, 2796, 1290, 3.0f, lnv_time_now_ns());
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK_EQ_U64(ai_.frames, frames + 1u);

    /* A system whose preferences are not known here is no error: the log is what a user sends when something is. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_SYSTEM_PREFS_CHANGED;
    ev.timestamp_ns = lnv_time_now_ns();
    LNV_CHECK_OK(lnv_platform_queue_event_(ai_.platform, &ev, NULL, 0u));
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    if (ai_.log_len > 0u) lnv_test_failf(__FILE__, __LINE__, "in the log: %s", ai_.log);

    LNV_CHECK_EQ_INT(lnv_app_run(m.app), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(strstr(ai_.log, "lnv_ios_main") != NULL);
    lnv_app_quit(m.app);
    LNV_CHECK(!lnv_app_ios_turn_(&m, &next, &limit));
    {
        LnvApp *app = m.app;
        lnv_window_destroy(ai_.w);
        lnv_app_ios_stop_(&m);
        LNV_CHECK_EQ_U64(ai_.stops, 1u);
        LNV_CHECK(ai_.stopped == app && m.app == NULL);
    }
    ai_close_();
}

static void test_app_ios_ends(void)
{
    LnvAppIos_ m;
    int64_t next = 0;
    float limit = -1.0f;
    LNV_REQUIRE(ai_open_());
    m = ai_main_(NULL);
    LNV_REQUIRE(lnv_app_ios_start_(&m));
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    lnv_window_destroy(ai_.w);                   /* the last window: as lnv_app_run */
    LNV_CHECK(!lnv_app_ios_turn_(&m, &next, &limit));
    lnv_app_ios_stop_(&m);                       /* no function of the application's: destroyed all the same */
    LNV_CHECK(m.app == NULL);
    ai_close_();

    LNV_REQUIRE(ai_open_());
    ai_.made = LNV_ERR_IO;
    m = ai_main_(ai_stop_);
    LNV_CHECK(!lnv_app_ios_start_(&m));
    ai_.made = LNV_OK;
    ai_.no_app = true;
    LNV_CHECK(!lnv_app_ios_start_(&m));
    LNV_CHECK_EQ_U64(ai_.stops, 0u);
    ai_close_();
}

/* The timer goes on in the background, where there are no frames, and does not ask for one. */
static void test_app_ios_timer(void)
{
    LnvAppIos_ m;
    int64_t next = 0;
    float limit = 0.0f;
    uint32_t i, frames;
    LNV_REQUIRE(ai_open_());
    m = ai_main_(ai_stop_);
    LNV_REQUIRE(lnv_app_ios_start_(&m));
    LNV_CHECK_EQ_INT(lnv_app_set_timer(NULL, LNV_NS_PER_SEC, ai_tick_, &ai_), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_app_set_timer(m.app, 1000, ai_tick_, &ai_), LNV_ERR_INVALID_ARGUMENT);
    for (i = 0u; i < 5u; ++i) LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK(next == INT64_MAX);
    LNV_CHECK_OK(lnv_app_set_timer(m.app, INT64_MAX, ai_tick_, &ai_));     /* never, not long ago */
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK(next > lnv_time_now_ns() + 300 * (int64_t)24 * 3600 * LNV_NS_PER_SEC);
    LNV_CHECK_EQ_U64(ai_.ticks, 0u);
    LNV_CHECK_OK(lnv_app_set_timer(m.app, 30 * LNV_NS_PER_MS, ai_tick_, &ai_));
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK(next < lnv_time_now_ns() + 40 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(ai_.ticks, 0u);
    lnv_mobile_background_(ai_.platform, &ai_.shell, lnv_time_now_ns());
    frames = ai_.frames;
    lnv_sleep_ns(100 * LNV_NS_PER_MS);             /* three are due: one comes */
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK_EQ_U64(ai_.ticks, 1u);
    LNV_CHECK(next != INT64_MAX && next > lnv_time_now_ns() - 5 * LNV_NS_PER_MS);
    lnv_sleep_ns(40 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK_EQ_U64(ai_.ticks, 2u);
    LNV_CHECK_EQ_U64(ai_.frames, frames);
    lnv_sleep_ns(40 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK(next == INT64_MAX);                  /* ended from inside */
    lnv_sleep_ns(40 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK_EQ_U64(ai_.ticks, 3u);
    lnv_window_destroy(ai_.w);
    lnv_app_ios_stop_(&m);
    ai_close_();
}

static const char *ai_said_(LnvAppIos_ *m, const LnvMobileAudio_ *what, uint32_t count)
{
    int64_t next = 0;
    float limit = 0.0f;
    uint32_t i;
    memset(ai_.said, 0, sizeof(ai_.said));
    for (i = 0u; i < count; ++i) lnv_mobile_audio_(ai_.platform, what[i], lnv_time_now_ns());
    LNV_CHECK(lnv_app_ios_turn_(m, &next, &limit));
    return ai_.said;
}

/* A call: pause, and go on if the system says so. Headphones: pause, and that is all. */
static void test_app_ios_audio(void)
{
    static const LnvMobileAudio_ call[] = {LNV_MOBILE_AUDIO_TAKEN_, LNV_MOBILE_AUDIO_GO_ON_, LNV_MOBILE_AUDIO_GO_ON_};
    static const LnvMobileAudio_ player[] = {LNV_MOBILE_AUDIO_TAKEN_, LNV_MOBILE_AUDIO_GIVEN_, LNV_MOBILE_AUDIO_GO_ON_};
    static const LnvMobileAudio_ route[] = {LNV_MOBILE_AUDIO_REROUTED_, LNV_MOBILE_AUDIO_PLUGGED_, LNV_MOBILE_AUDIO_UNPLUGGED_, LNV_MOBILE_AUDIO_GO_ON_};
    static const LnvMobileAudio_ both[] = {LNV_MOBILE_AUDIO_TAKEN_, LNV_MOBILE_AUDIO_UNPLUGGED_, LNV_MOBILE_AUDIO_GO_ON_};
    LnvAppIos_ m;
    LNV_REQUIRE(ai_open_());
    m = ai_main_(ai_stop_);
    LNV_REQUIRE(lnv_app_ios_start_(&m));
    LNV_CHECK(strcmp(ai_said_(&m, call, 3u), "") == 0);  /* nobody asked */
    LNV_CHECK_EQ_INT(lnv_app_set_audio_suspend_hook(NULL, ai_suspend_, &ai_), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_app_set_audio_suspend_hook(m.app, ai_suspend_, &ai_));
    LNV_CHECK(strcmp(ai_said_(&m, call, 3u), "pg") == 0);
    LNV_CHECK(strcmp(ai_said_(&m, player, 3u), "p") == 0);
    LNV_CHECK(strcmp(ai_said_(&m, route, 4u), "p") == 0);
    LNV_CHECK(strcmp(ai_said_(&m, both, 3u), "pp") == 0);
    ai_.takes_audio = true;
    LNV_CHECK(strcmp(ai_said_(&m, call, 3u), "") == 0);
    ai_.takes_audio = false;
    LNV_CHECK_OK(lnv_app_set_audio_suspend_hook(m.app, NULL, NULL));
    LNV_CHECK(strcmp(ai_said_(&m, call, 3u), "") == 0);
    lnv_window_destroy(ai_.w);
    lnv_app_ios_stop_(&m);

    ai_close_();
}

/* The display calls again at its next refresh: when the queue in front of it is full, no frame is drawn, once, and it is one shorter (KI-2271). */
static LnvResult ai_wait_(LnvGpuSwapchain *sc, int64_t timeout_ns)
{
    LNV_UNUSED(sc);
    ai_.waits++;
    if (timeout_ns < 0 || timeout_ns > 4 * LNV_NS_PER_MS) ai_.long_waits++;   /* the touches come on this thread, too */
    return ai_.queue_full ? LNV_ERR_TIMEOUT : LNV_OK;
}

static void test_app_ios_queue(void)
{
    LnvAppIos_ m;
    int64_t next = 0;
    float limit = -1.0f;
    uint32_t i, frames, passed;
    LnvAppPresentHooksForTest_ hooks;
    LNV_REQUIRE(ai_open_());
    memset(&hooks, 0, sizeof(hooks));
    hooks.create_platform = ai_create_platform_;
    hooks.create_device = ai_create_device_;
    hooks.wait_swapchain = ai_wait_;
    lnv_app_set_present_hooks_for_test_(&hooks);
    m = ai_main_(ai_stop_);
    LNV_REQUIRE(lnv_app_ios_start_(&m));
    lnv_window_set_frame_mode(ai_.w, LNV_FRAME_CONTINUOUS);
    for (i = 0u; i < 3u; ++i) LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));

    /* Full once: this turn draws nothing and wants to be called again at once, the next one draws. */
    frames = ai_.frames;
    ai_.queue_full = true;
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK_EQ_U64(ai_.frames, frames);
    LNV_CHECK_EQ_INT(next, 0);
    ai_.queue_full = false;
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK_EQ_U64(ai_.frames, frames + 1u);

    /* Full again and again: the GPU needs that long. Then it only costs frames, and they are drawn. */
    ai_.queue_full = true;
    for (i = passed = 0u; i < 40u; ++i) {
        frames = ai_.frames;
        LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
        if (ai_.frames == frames) passed++;
    }
    LNV_CHECK(passed <= 1u);
    LNV_CHECK(ai_.waits > 40u);
    LNV_CHECK_EQ_U64(ai_.long_waits, 0u);

    lnv_window_destroy(ai_.w);
    lnv_app_ios_stop_(&m);
    ai_close_();
}

/* A window that has another size is drawn whatever the queue is like: the picture of the old size would be seen stretched. */
static void test_app_ios_queue_resized(void)
{
    LnvAppIos_ m;
    int64_t next = 0;
    float limit = -1.0f;
    uint32_t i, frames;
    LnvAppPresentHooksForTest_ hooks;
    LNV_REQUIRE(ai_open_());
    memset(&hooks, 0, sizeof(hooks));
    hooks.create_platform = ai_create_platform_;
    hooks.create_device = ai_create_device_;
    hooks.wait_swapchain = ai_wait_;
    lnv_app_set_present_hooks_for_test_(&hooks);
    m = ai_main_(ai_stop_);
    LNV_REQUIRE(lnv_app_ios_start_(&m));
    lnv_window_set_frame_mode(ai_.w, LNV_FRAME_CONTINUOUS);
    for (i = 0u; i < 3u; ++i) LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    frames = ai_.frames;
    ai_.queue_full = true;
    lnv_mobile_configured_(ai_.platform, &ai_.shell, 2796, 1290, 3.0f, lnv_time_now_ns());
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));
    LNV_CHECK_EQ_U64(ai_.frames, frames + 1u);
    LNV_CHECK(lnv_app_ios_turn_(&m, &next, &limit));                       /* and now it is the time to leave one out */
    LNV_CHECK_EQ_U64(ai_.frames, frames + 1u);
    lnv_window_destroy(ai_.w);
    lnv_app_ios_stop_(&m);
    ai_close_();
}

static LnvResult ai_acquire_(LnvGpuSwapchain *sc, LnvGpuTexture *out)
{
    ai_.acquires++;
    if (ai_.acquire_ns != 0) lnv_sleep_ns(ai_.acquire_ns);
    return ai_.no_target ? LNV_ERR_BUSY : lnv_gpu_swapchain_acquire(sc, out);
}

static LnvResult ai_set_feedback_(LnvGpuSwapchain *sc, bool on)
{
    LNV_UNUSED(sc);
    if (ai_.cannot_tell) return LNV_ERR_UNSUPPORTED;
    ai_.asked += on ? 1u : 0u;
    ai_.feedback = on;
    return LNV_OK;
}

static uint32_t ai_poll_feedback_(LnvGpuSwapchain *sc, LnvGpuPresentFeedback *out, uint32_t max_count)
{
    const uint64_t now = lnv_gpu_swapchain_present_count(sc);
    uint32_t n = 0u;
    for (; ai_.told < now && n < max_count; ++n) {
        memset(&out[n], 0, sizeof(out[n]));
        out[n].present = ++ai_.told;
        out[n].display_ns = ai_.leaves_out ? -1 : lnv_time_now_ns();
        out[n].flags = ai_.leaves_out ? LNV_GPU_PRESENT_FEEDBACK_DROPPED : 0u;
    }
    return n;
}

static void ai_seen_(const LnvPresentInfo *info, void *user)
{
    if ((info->flags & LNV_PRESENT_INFO_DROPPED) != 0u) ((AiFx_ *)user)->left_out++;
}

/* The turns until nothing is to be drawn any more; the frames of them. */
static uint32_t ai_quiet_(LnvAppIos_ *m)
{
    const uint32_t before = ai_.frames;
    int64_t next = 0;
    float limit = -1.0f;
    uint32_t i;
    for (i = 0u; i < 20u; ++i) LNV_CHECK(lnv_app_ios_turn_(m, &next, &limit));
    return ai_.frames - before;
}

/* An application comes back, and what it draws at once is not used, or there is nothing yet to draw into: the display would show what it
 * was before, or nothing, until something moves. It is drawn again when the window has the focus, and not for ever. Hardly any application
 * asks what became of its frames: then the window asks by itself (KI-2285), and only until it knows. */
static void ai_back_(bool listens)
{
    LnvAppIos_ m;
    uint32_t k;
    LnvAppPresentHooksForTest_ hooks;
    LNV_REQUIRE(ai_open_());
    memset(&hooks, 0, sizeof(hooks));
    hooks.create_platform = ai_create_platform_;
    hooks.create_device = ai_create_device_;
    hooks.acquire_swapchain = ai_acquire_;
    hooks.set_feedback = ai_set_feedback_;
    hooks.poll_feedback = ai_poll_feedback_;
    lnv_app_set_present_hooks_for_test_(&hooks);
    m = ai_main_(ai_stop_);
    LNV_REQUIRE(lnv_app_ios_start_(&m));
    if (listens) LNV_CHECK_OK(lnv_window_set_present_callback(ai_.w, ai_seen_, &ai_));
    LNV_CHECK(ai_quiet_(&m) >= 1u);
    LNV_CHECK_EQ_U64(ai_quiet_(&m), 0u);
    LNV_CHECK(ai_.feedback == listens);
    for (k = 0u; k < 4u; ++k) {
        const uint32_t left_out = ai_.left_out, asked = ai_.asked;
        uint32_t early, late;
        lnv_mobile_focus_(ai_.platform, &ai_.shell, false, lnv_time_now_ns());
        lnv_mobile_background_(ai_.platform, &ai_.shell, lnv_time_now_ns());
        LNV_CHECK_EQ_U64(ai_quiet_(&m), 0u);
        ai_.leaves_out = k == 1u || k == 2u;
        ai_.no_target = k == 3u;
        lnv_mobile_foreground_(ai_.platform, &ai_.shell, lnv_time_now_ns());
        early = ai_quiet_(&m);
        LNV_CHECK_EQ_U64(ai_.asked - asked, listens ? 0u : 1u);
        LNV_CHECK(ai_.feedback == (listens || k == 3u));                     /* nothing was drawn yet: still to be seen */
        if (k == 1u) ai_.leaves_out = false;
        ai_.no_target = false;
        lnv_mobile_focus_(ai_.platform, &ai_.shell, true, lnv_time_now_ns());
        late = ai_quiet_(&m);
        /* All is well; not used until it has the focus; never used; there was nothing to draw into. */
        LNV_CHECK_EQ_U64(early, k == 0u ? 1u : k == 3u ? 0u : 2u);
        LNV_CHECK_EQ_U64(late, k == 2u ? 2u : 1u);
        LNV_CHECK(ai_.feedback == listens);
        if (listens) LNV_CHECK_EQ_U64(ai_.left_out - left_out, k == 1u ? 2u : k == 2u ? 4u : 0u);
        ai_.leaves_out = false;
        LNV_CHECK_EQ_U64(ai_quiet_(&m), 0u);
        /* The focus alone is no reason. */
        lnv_mobile_focus_(ai_.platform, &ai_.shell, false, lnv_time_now_ns());
        lnv_mobile_focus_(ai_.platform, &ai_.shell, true, lnv_time_now_ns());
        LNV_CHECK_EQ_U64(ai_quiet_(&m), 0u);
        lnv_window_request_frame(ai_.w);
        LNV_CHECK_EQ_U64(ai_quiet_(&m), 1u);
    }
    if (!listens) {
        uint32_t asked = ai_.asked;
        /* One that always moves: it is asked until the display has used a frame, not as long as it moves. */
        lnv_mobile_focus_(ai_.platform, &ai_.shell, false, lnv_time_now_ns());
        lnv_mobile_background_(ai_.platform, &ai_.shell, lnv_time_now_ns());
        LNV_CHECK_EQ_U64(ai_quiet_(&m), 0u);
        lnv_window_set_frame_mode(ai_.w, LNV_FRAME_CONTINUOUS);
        ai_.leaves_out = true;
        lnv_mobile_foreground_(ai_.platform, &ai_.shell, lnv_time_now_ns());
        LNV_CHECK(ai_quiet_(&m) > 10u);
        LNV_CHECK(ai_.feedback && ai_.asked == asked + 1u);
        ai_.leaves_out = false;
        LNV_CHECK(ai_quiet_(&m) > 10u);
        LNV_CHECK(!ai_.feedback);
        ai_.leaves_out = true;
        lnv_mobile_focus_(ai_.platform, &ai_.shell, true, lnv_time_now_ns());
        LNV_CHECK(ai_quiet_(&m) > 10u);
        LNV_CHECK(ai_.feedback);
        lnv_window_set_frame_mode(ai_.w, LNV_FRAME_ON_DEMAND);
        ai_.leaves_out = false;
        (void)ai_quiet_(&m);
        LNV_CHECK(!ai_.feedback);
        LNV_CHECK_EQ_U64(ai_quiet_(&m), 0u);
        /* Nobody can tell: drawn once, and that is all. */
        asked = ai_.asked;
        ai_.cannot_tell = true;
        lnv_mobile_background_(ai_.platform, &ai_.shell, lnv_time_now_ns());
        LNV_CHECK_EQ_U64(ai_quiet_(&m), 0u);
        lnv_mobile_foreground_(ai_.platform, &ai_.shell, lnv_time_now_ns());
        LNV_CHECK_EQ_U64(ai_quiet_(&m), 1u);
        LNV_CHECK_EQ_U64(ai_.asked, asked);
        ai_.cannot_tell = false;
    }
    lnv_window_destroy(ai_.w);
    lnv_app_ios_stop_(&m);
    ai_close_();
}

static void test_app_ios_back(void) { ai_back_(true); }
static void test_app_ios_back_alone(void) { ai_back_(false); }

/* The turns as the display link and the timer of the backend make them, for `ns` or until there is a frame; how long that was. The first
 * is when the last one has asked for it, or at once after ai_wake_. */
static int64_t ai_next_;
static void ai_wake_(void) { ai_next_ = 0; }
static int64_t ai_run_(LnvAppIos_ *m, int64_t ns, bool until_frame, uint32_t *turns)
{
    const int64_t from = lnv_time_now_ns();
    const uint32_t frames = ai_.frames;
    int64_t now = from;
    float limit = -1.0f;
    for (*turns = 0u; now - from < ns && (!until_frame || ai_.frames == frames); now = lnv_time_now_ns()) {
        if (ai_next_ != 0 && ai_next_ > now) {
            const int64_t left = ai_next_ == INT64_MAX ? 10 * LNV_NS_PER_MS : ai_next_ - now;
            lnv_sleep_ns(left < 10 * LNV_NS_PER_MS ? left : 10 * LNV_NS_PER_MS);
            if (ai_next_ > lnv_time_now_ns()) continue;
        }
        *turns += 1u;
        LNV_CHECK(lnv_app_ios_turn_(m, &ai_next_, &limit));
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    return lnv_time_now_ns() - from;
}

/* The system keeps every image: a window that it has not connected with the display, or one that is covered. Asking for one takes a second,
 * and touches wait as long. It is asked now and then, and at once when the display has used a frame. */
static void test_app_ios_stuck(void)
{
    LnvAppIos_ m;
    uint32_t k, turns;
    LnvAppPresentHooksForTest_ hooks;
    LNV_REQUIRE(ai_open_());
    memset(&hooks, 0, sizeof(hooks));
    hooks.create_platform = ai_create_platform_;
    hooks.create_device = ai_create_device_;
    hooks.acquire_swapchain = ai_acquire_;
    hooks.set_feedback = ai_set_feedback_;
    hooks.poll_feedback = ai_poll_feedback_;
    lnv_app_set_present_hooks_for_test_(&hooks);
    m = ai_main_(ai_stop_);
    LNV_REQUIRE(lnv_app_ios_start_(&m));
    LNV_CHECK(ai_quiet_(&m) >= 1u);
    for (k = 0u; k < 3u; ++k) {                                              /* it gives one after all; none; and the application listens, too */
        int64_t took;
        if (k == 2u) LNV_CHECK_OK(lnv_window_set_present_callback(ai_.w, ai_seen_, &ai_));
        lnv_window_set_frame_mode(ai_.w, LNV_FRAME_CONTINUOUS);
        ai_wake_();
        ai_.leaves_out = true;
        ai_.no_target = k == 1u;
        ai_.acquire_ns = 910 * LNV_NS_PER_MS;
        ai_.acquires = 0u;
        (void)ai_run_(&m, 2600 * LNV_NS_PER_MS, false, &turns);               /* 0.9 there, 0.5 rest, 0.9, and 1 of rest */
        LNV_CHECK(ai_.acquires == 2u);
        LNV_CHECK(turns < 60u);                                              /* and it is not a loop that turns */
        LNV_CHECK(ai_.feedback);
        ai_.acquire_ns = 0;
        ai_.leaves_out = ai_.no_target = false;
        if (k == 1u) {                                                       /* nothing was given that could be used: the next try */
            LNV_CHECK(ai_run_(&m, 1500 * LNV_NS_PER_MS, true, &turns) < 1400 * LNV_NS_PER_MS);
        } else {
            ai_.told -= 1u;                                                  /* the last one comes to the display after all */
            took = ai_run_(&m, 2000 * LNV_NS_PER_MS, true, &turns);
            /* It looks every 100 ms. Not before the next try, if it did not look: that is 700 away. A busy machine needs some of what is between. */
            if (took > 400 * LNV_NS_PER_MS) lnv_test_failf(__FILE__, __LINE__, "%u: a frame after %.0f ms", k, (double)took / 1e6);
        }
        LNV_CHECK_EQ_INT(ai_.feedback, k == 2u);                             /* nobody else wants to know */
        ai_.acquires = 0u;
        (void)ai_run_(&m, 60 * LNV_NS_PER_MS, false, &turns);
        LNV_CHECK(ai_.acquires >= 5u);
        /* Nothing to draw: nobody asks, however long that would take. */
        lnv_window_set_frame_mode(ai_.w, LNV_FRAME_ON_DEMAND);
        (void)ai_quiet_(&m);
        ai_.acquires = 0u;
        ai_.acquire_ns = 910 * LNV_NS_PER_MS;
        ai_wake_();
        (void)ai_run_(&m, 30 * LNV_NS_PER_MS, false, &turns);
        LNV_CHECK(ai_.acquires == 0u && turns <= 2u);
        ai_.acquire_ns = 0;
    }
    /* Back from the background, or with another size: it is worth a try. */
    for (k = 0u; k < 2u; ++k) {
        ai_.no_target = true;
        lnv_window_request_frame(ai_.w);
        LNV_CHECK_EQ_U64(ai_quiet_(&m), 0u);
        ai_.no_target = false;
        LNV_CHECK_EQ_U64(ai_quiet_(&m), 0u);
        if (k == 0u) {
            lnv_mobile_configured_(ai_.platform, &ai_.shell, 2796, 1290, 3.0f, lnv_time_now_ns());
        } else {
            lnv_mobile_background_(ai_.platform, &ai_.shell, lnv_time_now_ns());
            lnv_mobile_foreground_(ai_.platform, &ai_.shell, lnv_time_now_ns());
        }
        LNV_CHECK(ai_quiet_(&m) >= 1u);
    }
    /* It is stuck, and there is nothing more to draw: nobody looks four times a second whether it still is. */
    ai_.leaves_out = true;
    ai_.acquire_ns = 910 * LNV_NS_PER_MS;
    ai_.acquires = 0u;
    lnv_window_request_frame(ai_.w);
    ai_wake_();
    (void)ai_run_(&m, 1000 * LNV_NS_PER_MS, false, &turns);
    LNV_CHECK_EQ_U64(ai_.acquires, 1u);
    (void)ai_run_(&m, 350 * LNV_NS_PER_MS, false, &turns);
    LNV_CHECK_EQ_U64(ai_.acquires, 1u);
    LNV_CHECK(turns <= 2u);
    ai_.acquire_ns = 0;
    ai_.leaves_out = false;
    lnv_window_destroy(ai_.w);
    lnv_app_ios_stop_(&m);
    ai_close_();
}

LNV_TEST_SUITE(app_ios) = {
    {"app.ios.args", test_app_ios_args},
    {"app.ios.turns", test_app_ios_turns},
    {"app.ios.ends", test_app_ios_ends},
    {"app.ios.timer", test_app_ios_timer},
    {"app.ios.audio", test_app_ios_audio},
    {"app.ios.queue", test_app_ios_queue},
    {"app.ios.queue_resized", test_app_ios_queue_resized},
    {"app.ios.back", test_app_ios_back},
    {"app.ios.back_alone", test_app_ios_back_alone},
    {"app.ios.stuck", test_app_ios_stuck},
};
LNV_TEST_SUITE_COUNT(app_ios);
