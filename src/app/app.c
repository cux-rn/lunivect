/*
 * Lunivect App - the Standalone main loop (T1-APP-01, RFC-0003, 09-frame-scheduling).
 * SPDX-License-Identifier: MIT
 *
 * One iteration (app_iterate_):
 *   1. For every window that wants a frame, wait outside any GPU frame until its swapchain has
 *      room (lnv_gpu_swapchain_wait). With nothing to render, sleep in lnv_platform_wait_event
 *      without a timeout (no periodic wake-ups, B-IDLE).
 *   2. Sample input: handle every pending platform event. Pumping happens only here, outside GPU
 *      frames, so the Windows modal resize loop it may enter can render (app_live_resize_).
 *   3. Render each window that wants a frame, one GPU frame per window.
 * Windows destroyed from callbacks are only marked dead and freed at the end of the iteration.
 */
#include "lunivect/app.h"

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#  include <wchar.h>
#endif

#define LNV_APP_STATS_DEFAULT 10000u
#define LNV_APP_RETRY_NS (250 * LNV_NS_PER_MS)          /* device recovery retry while the driver resets */
#define LNV_APP_SLOT_WAIT_NS (1000 * LNV_NS_PER_MS)     /* longest wait for a swapchain slot */

struct LnvWindow {
    LnvApp *app;
    LnvWindow *next;
    LnvPlatformWindow *pw;
    LnvGpuSwapchain *sc;
    uint32_t id;
    LnvFrameMode mode;
    LnvGpuFormat format;
    void *user;
    uint64_t frame_number;
    bool dirty;          /* a frame was requested */
    bool animating;      /* the last frame callback asked for another */
    bool visible;
    bool minimized;
    bool blocked;        /* the swapchain could not present (0 x 0): wait for a window event */
    bool dead;           /* destroyed inside a callback: freed at the end of the iteration */
};

struct LnvApp {
    LnvContext *ctx;
    const LnvAllocator *allocator;
    LnvPlatform *platform;
    LnvGpuDevice *device;
    LnvAppCallbacks cb;
    LnvWindow *windows;
    uint32_t depth;               /* > 0 inside an iteration or a callback */
    bool in_frame;                /* a GPU frame is open */
    LnvAtomicU32 quit;
    bool lost;                    /* the device is lost; recovery pending */
    int64_t next_recovery_ns;
    LnvResult fatal;              /* returned by run/poll once set */
    int64_t refresh_ns;
    LnvAppCounters counters;
    LnvFrameStats *stats;
    uint64_t *stats_gpu_frame;    /* GPU frame number while gpu_time_ns is pending; 0 = resolved */
    uint32_t stats_cap, stats_head, stats_count;
    bool timing_enabled;
};

static LnvResult lnv_app_enter_(const LnvApp *app, const char *fn)
{
    if (lnv_context_check_thread(app->ctx) != LNV_OK) {
        return lnv_context_fail(app->ctx, LNV_ERR_WRONG_THREAD, "%s: called from a thread that does not own the app", fn);
    }
    return LNV_OK;
}

static bool lnv_app_quitting_(LnvApp *app)
{
    return lnv_atomic_load_u32(&app->quit, LNV_ORDER_ACQUIRE) != 0;
}

static void lnv_app_set_quit_(LnvApp *app)
{
    lnv_atomic_store_u32(&app->quit, 1u, LNV_ORDER_RELEASE);
}

static LnvWindow *lnv_app_find_(const LnvApp *app, uint32_t id)
{
    LnvWindow *w;
    if (id == 0) return NULL;
    for (w = app->windows; w != NULL; w = w->next) {
        if (w->id == id && !w->dead) return w;
    }
    return NULL;
}

static bool lnv_app_wants_frame_(const LnvWindow *w)
{
    return !w->dead && w->visible && !w->minimized && !w->blocked &&
           (w->dirty || w->animating || w->mode == LNV_FRAME_CONTINUOUS);
}

/* The refresh period of the main display (09 §4 needs a period; per-window displays are not in
 * the Platform API yet). 60 Hz when unknown. */
static void lnv_app_update_refresh_(LnvApp *app)
{
    LnvDisplayInfo info;
    app->refresh_ns = 16666667;
    if (lnv_platform_display_count(app->platform) > 0 && lnv_platform_display_info(app->platform, 0, &info) == LNV_OK &&
        info.refresh_rate >= 1.0f) {
        app->refresh_ns = (int64_t)(1e9 / (double)info.refresh_rate + 0.5);
    }
}

/* ==== Events ==================================================================================== */

static void lnv_app_handle_event_(LnvApp *app, const LnvEvent *ev)
{
    LnvWindow *w = lnv_app_find_(app, ev->window_id);
    bool handled = false;
    if (w != NULL) {
        switch (ev->type) {
        case LNV_EVENT_WINDOW_SHOWN:
            w->visible = true;
            w->dirty = true;
            break;
        case LNV_EVENT_WINDOW_HIDDEN: w->visible = false; break;
        case LNV_EVENT_WINDOW_MINIMIZED: w->minimized = true; break;
        case LNV_EVENT_WINDOW_RESTORED:
        case LNV_EVENT_WINDOW_MAXIMIZED:
            w->minimized = false;
            w->blocked = false;
            w->dirty = true;
            break;
        case LNV_EVENT_WINDOW_EXPOSED:
        case LNV_EVENT_WINDOW_RESIZED:
        case LNV_EVENT_WINDOW_SCALE_CHANGED:
        case LNV_EVENT_WINDOW_ENTER_FULLSCREEN:
        case LNV_EVENT_WINDOW_LEAVE_FULLSCREEN:
            w->blocked = false;
            w->dirty = true;
            break;
        default: break;
        }
    }
    if (ev->type == LNV_EVENT_DISPLAYS_CHANGED) lnv_app_update_refresh_(app);
    if (app->cb.event != NULL) {
        app->depth++;
        handled = app->cb.event(app->cb.user, app, ev);
        app->depth--;
    }
    if (handled) return;
    if (ev->type == LNV_EVENT_QUIT_REQUESTED) {
        lnv_app_set_quit_(app);
    } else if (ev->type == LNV_EVENT_WINDOW_CLOSE_REQUESTED) {
        LnvWindow *it;
        bool any = false;
        w = lnv_app_find_(app, ev->window_id);   /* the callback may have destroyed it */
        if (w != NULL) {
            (void)lnv_platform_window_hide(w->pw);
            w->visible = false;
        }
        for (it = app->windows; it != NULL; it = it->next) any = any || (!it->dead && it->visible);
        if (!any) lnv_app_set_quit_(app);
    }
}

/* App's own events (device loss) go to the event callback only. */
static void lnv_app_post_(LnvApp *app, LnvEventType type)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = lnv_time_now_ns();
    lnv_app_handle_event_(app, &ev);
}

static void lnv_app_drain_events_(LnvApp *app)
{
    LnvEvent ev;
    while (lnv_platform_poll_event(app->platform, &ev)) lnv_app_handle_event_(app, &ev);
}

/* ==== Device loss (RFC-0001) ===================================================================== */

/* Called when a GPU call reported loss, and on every iteration while it lasts. */
static void lnv_app_recover_(LnvApp *app)
{
    LnvResult r;
    LnvWindow *w;
    if (!app->lost) {
        app->lost = true;
        app->next_recovery_ns = 0;
        LNV_LOG_WARNF(app->ctx, "app", "GPU device lost; recovering");
        lnv_app_post_(app, LNV_EVENT_GPU_DEVICE_LOST);   /* owners destroy imported textures here */
    }
    if (lnv_time_now_ns() < app->next_recovery_ns) return;
    r = lnv_gpu_device_recover(app->device);
    if (r == LNV_OK) {
        app->lost = false;
        app->counters.device_recoveries++;
        for (w = app->windows; w != NULL; w = w->next) {
            w->dirty = true;
            w->blocked = false;
        }
        LNV_LOG_INFOF(app->ctx, "app", "GPU device recovered (generation %llu)",
                      (unsigned long long)lnv_gpu_device_generation(app->device));
        lnv_app_post_(app, LNV_EVENT_GPU_DEVICE_RESTORED);
    } else if (r == LNV_ERR_NOT_IMPLEMENTED || r == LNV_ERR_UNSUPPORTED) {
        app->fatal = lnv_context_fail(app->ctx, LNV_ERR_DEVICE_LOST,
                                      "lnv_app: the GPU device was lost and the %s backend cannot recover (%s)",
                                      lnv_gpu_backend_name(lnv_gpu_device_backend(app->device)), lnv_result_name(r));
    } else {
        app->next_recovery_ns = lnv_time_now_ns() + LNV_APP_RETRY_NS;   /* the driver may still be resetting */
    }
}

/* ==== Rendering ================================================================================== */

static void lnv_app_record_stats_(LnvApp *app, const LnvFrameStats *st, uint64_t gpu_frame)
{
    if (app->stats_cap == 0) return;
    app->stats[app->stats_head] = *st;
    app->stats_gpu_frame[app->stats_head] = app->timing_enabled ? gpu_frame : 0u;
    app->stats_head = (app->stats_head + 1u) % app->stats_cap;
    if (app->stats_count < app->stats_cap) app->stats_count++;
}

/* Fill gpu_time_ns for frames that completed before the latest begin_frame (RFC-0005). */
static void lnv_app_collect_gpu_times_(LnvApp *app)
{
    uint32_t i;
    if (!app->timing_enabled || app->stats_count == 0 || app->stats_cap == 0) return;
    for (i = 0; i < app->stats_count; ++i) {
        uint32_t idx = (app->stats_head + app->stats_cap - 1u - i) % app->stats_cap;
        uint64_t gf = app->stats_gpu_frame[idx];
        LnvGpuFrameTiming ft;
        LnvResult r;
        if (gf == 0u) break;
        r = lnv_gpu_frame_timing(app->device, gf, &ft, NULL, 0);
        if (r == LNV_OK) {
            app->stats[idx].gpu_time_ns = ft.gpu_ns > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)ft.gpu_ns;
            app->stats_gpu_frame[idx] = 0u;
        } else if (r != LNV_ERR_BUSY) {
            app->stats_gpu_frame[idx] = 0u;
        }
    }
}

/* One GPU frame for one window. Returns the first error (LNV_ERR_DEVICE_LOST among them). */
static LnvResult lnv_app_render_(LnvApp *app, LnvWindow *w, bool live, int64_t t_wait_end, int64_t t_input)
{
    int32_t pw = 0, ph = 0;
    LnvGpuTexture target;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuFrameInfo finfo;
    LnvAppFrame fr;
    LnvFrameStats st;
    LnvResult r, r2;
    bool acquired = false, again = false, recorded = false;
    lnv_platform_window_pixel_size(w->pw, &pw, &ph);
    if (pw <= 0 || ph <= 0) {
        w->blocked = true;
        return LNV_OK;
    }
    r = lnv_gpu_swapchain_resize(w->sc, (uint32_t)pw, (uint32_t)ph);   /* no-op when unchanged */
    if (r != LNV_OK) return r;
    memset(&finfo, 0, sizeof(finfo));
    r = lnv_gpu_begin_frame(app->device, &finfo);
    if (r != LNV_OK) return r;
    lnv_app_collect_gpu_times_(app);
    app->in_frame = true;
    memset(&st, 0, sizeof(st));
    st.gpu_time_ns = -1;
    r = lnv_gpu_swapchain_acquire(w->sc, &target);
    if (r == LNV_OK) {
        acquired = true;
        r = lnv_gpu_acquire_command_buffer(app->device, &cmd);
    }
    if (r == LNV_OK) {
        w->frame_number++;
        memset(&fr, 0, sizeof(fr));
        fr.window = w;
        fr.window_user = w->user;
        fr.device = app->device;
        fr.cmd = cmd;
        fr.target = target;
        fr.format = w->format;
        fr.width = (uint32_t)pw;
        fr.height = (uint32_t)ph;
        fr.scale = lnv_platform_window_content_scale(w->pw);
        fr.frame_number = w->frame_number;
        fr.refresh_interval_ns = app->refresh_ns;
        fr.present_time_ns = t_wait_end + app->refresh_ns;   /* 09 §4, third source; see RFC-0003 */
        fr.live_resize = live;
        st.window_id = w->id;
        st.flags = live ? LNV_FRAME_STATS_LIVE_RESIZE : 0u;
        st.frame_number = w->frame_number;
        st.t_wait_end_ns = t_wait_end;
        st.t_input_ns = t_input;
        st.t_present_predicted_ns = fr.present_time_ns;
        st.t_record_begin_ns = lnv_time_now_ns();
        app->depth++;
        again = app->cb.frame(app->cb.user, app, &fr);
        app->depth--;
        st.t_record_end_ns = lnv_time_now_ns();
        r = lnv_gpu_submit(app->device, cmd);   /* the callback's recording error, if any (logged) */
        st.t_submit_end_ns = lnv_time_now_ns();
        recorded = true;
    }
    if (acquired) {
        r2 = lnv_gpu_swapchain_present(w->sc);
        st.t_present_end_ns = lnv_time_now_ns();
        if (w->frame_number == 1u) {
            /* Benchmark-only trace markers ("app.startup"); message text is not a stable API. */
            lnv_context_log(app->ctx, LNV_LOG_TRACE, "app.startup", __FILE__, __LINE__, "first_present_done");
        }
        if (r == LNV_OK) r = r2;
    }
    r2 = lnv_gpu_end_frame(app->device);
    if (r == LNV_OK || r2 == LNV_ERR_DEVICE_LOST) r = r2;
    app->in_frame = false;
    if (r == LNV_ERR_BUSY) {   /* not presentable now (e.g. minimized): wait for a window event */
        w->blocked = true;
        return LNV_OK;
    }
    if (recorded) {
        w->dirty = false;
        w->animating = again;
        if (acquired && r == LNV_OK) {
            app->counters.frames++;
            if (live) app->counters.live_resize_frames++;
            lnv_app_record_stats_(app, &st, finfo.frame);
        }
    }
    return r;
}

/* After a render or wait error: device loss starts recovery; other errors are already logged. */
static void lnv_app_after_gpu_error_(LnvApp *app, LnvResult r)
{
    if (r == LNV_ERR_DEVICE_LOST || lnv_gpu_device_is_lost(app->device)) lnv_app_recover_(app);
}

/* ==== Window lifetime ============================================================================ */

static void lnv_window_free_(LnvWindow *w)
{
    LnvApp *app = w->app;
    LnvWindow **link;
    for (link = &app->windows; *link != NULL; link = &(*link)->next) {
        if (*link == w) {
            *link = w->next;
            break;
        }
    }
    if (w->sc != NULL) {
        lnv_gpu_swapchain_destroy(w->sc);
        /* Release the native swapchain before its window: Vulkan surfaces must not outlive it. */
        if (!lnv_gpu_device_is_lost(app->device) && lnv_gpu_wait_idle(app->device) == LNV_OK &&
            lnv_gpu_begin_frame(app->device, NULL) == LNV_OK) {
            lnv_app_collect_gpu_times_(app);
            (void)lnv_gpu_end_frame(app->device);
        }
    }
    lnv_platform_window_destroy(w->pw);
    lnv_free(app->allocator, w, sizeof(LnvWindow), LNV_ALIGNOF(LnvWindow));
    lnv_context_object_destroyed(app->ctx);
}

static void lnv_app_reap_(LnvApp *app)
{
    LnvWindow *w = app->windows;
    if (app->depth != 0) return;
    while (w != NULL) {
        LnvWindow *next = w->next;
        if (w->dead) lnv_window_free_(w);
        w = next;
    }
}

/* ==== Live resize (Platform callback, RFC-0003 §2) ============================================== */

static void lnv_app_live_resize_(void *user, LnvPlatform *platform, uint32_t window_id)
{
    LnvApp *app = (LnvApp *)user;
    LnvWindow *w;
    int64_t t;
    LnvResult r;
    LNV_UNUSED(platform);
    if (app->in_frame || app->lost || app->fatal != LNV_OK) return;
    app->depth++;
    lnv_app_drain_events_(app);   /* the events received so far; the platform does not pump here */
    w = lnv_app_find_(app, window_id);
    if (w != NULL && w->visible && !w->minimized) {
        t = lnv_time_now_ns();
        w->blocked = false;
        r = lnv_app_render_(app, w, true, t, t);
        if (r != LNV_OK) lnv_app_after_gpu_error_(app, r);
    }
    app->depth--;
    lnv_app_reap_(app);
}

/* ==== Main loop ================================================================================== */

static LnvResult lnv_app_iterate_(LnvApp *app, bool may_sleep)
{
    LnvWindow *w;
    LnvEvent ev;
    bool want = false;
    int64_t t_wait_end, t_input;
    LnvResult r;
    app->depth++;
    if (app->lost) lnv_app_recover_(app);
    /* 1. wait for room in the swapchains that will render (outside GPU frames), or sleep */
    if (!app->lost && app->fatal == LNV_OK) {
        for (w = app->windows; w != NULL; w = w->next) {
            if (!lnv_app_wants_frame_(w)) continue;
            want = true;
            r = lnv_gpu_swapchain_wait(w->sc, LNV_APP_SLOT_WAIT_NS);
            if (r != LNV_OK && r != LNV_ERR_TIMEOUT) {
                lnv_app_after_gpu_error_(app, r);
                break;
            }
        }
    }
    t_wait_end = lnv_time_now_ns();
    if (!want && may_sleep && !lnv_app_quitting_(app) && app->fatal == LNV_OK) {
        int64_t timeout = -1;
        if (app->lost) {
            timeout = app->next_recovery_ns - lnv_time_now_ns();
            if (timeout < 0) timeout = 0;
        }
        if (lnv_platform_wait_event(app->platform, timeout, &ev)) lnv_app_handle_event_(app, &ev);
        app->counters.wakeups++;
    }
    /* 2. sample input */
    lnv_app_drain_events_(app);
    t_input = lnv_time_now_ns();
    /* 3. render */
    if (!app->lost && app->fatal == LNV_OK) {
        for (w = app->windows; w != NULL; w = w->next) {
            if (!lnv_app_wants_frame_(w)) continue;
            r = lnv_app_render_(app, w, false, t_wait_end, t_input);
            if (r != LNV_OK) {
                lnv_app_after_gpu_error_(app, r);
                if (app->lost) break;
            }
        }
    }
    app->depth--;
    lnv_app_reap_(app);
    return app->fatal;
}

LnvResult lnv_app_run(LnvApp *app)
{
    LnvResult r;
    LNV_VERIFY_ARG(app != NULL);
    r = lnv_app_enter_(app, "lnv_app_run");
    if (r != LNV_OK) return r;
    if (app->depth != 0) return lnv_context_fail(app->ctx, LNV_ERR_PRECONDITION, "lnv_app_run: called from inside a callback");
    if (app->fatal != LNV_OK) return app->fatal;
    while (app->windows != NULL && !lnv_app_quitting_(app)) {
        r = lnv_app_iterate_(app, true);
        if (r != LNV_OK) return r;
    }
    lnv_atomic_store_u32(&app->quit, 0, LNV_ORDER_RELEASE);   /* consumed: run may be called again */
    return LNV_OK;
}

LnvResult lnv_app_poll(LnvApp *app, bool *out_quit)
{
    LnvResult r;
    if (out_quit != NULL) *out_quit = false;
    LNV_VERIFY_ARG(app != NULL);
    r = lnv_app_enter_(app, "lnv_app_poll");
    if (r != LNV_OK) return r;
    if (app->depth != 0) return lnv_context_fail(app->ctx, LNV_ERR_PRECONDITION, "lnv_app_poll: called from inside a callback");
    r = app->fatal != LNV_OK ? app->fatal : lnv_app_iterate_(app, false);
    if (out_quit != NULL) *out_quit = lnv_app_quitting_(app);
    return r;
}

void lnv_app_quit(LnvApp *app)
{
    if (app == NULL) return;
    lnv_app_set_quit_(app);
    lnv_platform_wake(app->platform);
}

void lnv_app_wake(LnvApp *app)
{
    if (app != NULL) lnv_platform_wake(app->platform);
}

/* ==== Creation =================================================================================== */

LnvResult lnv_app_create(LnvContext *ctx, const LnvAppDesc *desc, LnvApp **out_app)
{
    static const char fn[] = "lnv_app_create";
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformCaps caps;
    LnvApp *app;
    LnvResult r;
    LNV_VERIFY_ARG(out_app != NULL);
    *out_app = NULL;
    LNV_VERIFY_ARG(ctx != NULL && desc != NULL);
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        return lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD, "%s: not the context's owner thread", fn);
    }
    if (!LNV_DESC_HAS(desc, LnvAppDesc, frame_stats_capacity)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
    }
    if (desc->callbacks.frame == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: callbacks.frame is required", fn);
    }
    app = (LnvApp *)lnv_alloc(lnv_context_allocator(ctx), sizeof(LnvApp), LNV_ALIGNOF(LnvApp));
    if (app == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(app, 0, sizeof(*app));
    app->ctx = ctx;
    app->allocator = lnv_context_allocator(ctx);
    app->cb = desc->callbacks;
    app->stats_cap = desc->frame_stats_capacity != 0 ? desc->frame_stats_capacity : LNV_APP_STATS_DEFAULT;
    app->stats = (LnvFrameStats *)lnv_alloc_array(app->allocator, app->stats_cap, sizeof(LnvFrameStats),
                                                  LNV_ALIGNOF(LnvFrameStats));
    app->stats_gpu_frame = (uint64_t *)lnv_alloc_array(app->allocator, app->stats_cap, sizeof(uint64_t),
                                                       LNV_ALIGNOF(uint64_t));
    if (app->stats == NULL || app->stats_gpu_frame == NULL) {
        if (app->stats_gpu_frame != NULL) {
            lnv_free(app->allocator, app->stats_gpu_frame, (size_t)app->stats_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
        }
        if (app->stats != NULL) {
            lnv_free(app->allocator, app->stats, (size_t)app->stats_cap * sizeof(LnvFrameStats), LNV_ALIGNOF(LnvFrameStats));
        }
        lnv_free(app->allocator, app, sizeof(LnvApp), LNV_ALIGNOF(LnvApp));
        return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (%u frame statistics)", fn,
                                (unsigned)desc->frame_stats_capacity);
    }
    pd.app_name = desc->app_name;
    r = lnv_platform_create(ctx, &pd, &app->platform);
    if (r == LNV_OK) {
        /* Benchmark-only trace markers ("app.startup"); message text is not a stable API. */
        lnv_context_log(ctx, LNV_LOG_TRACE, "app.startup", __FILE__, __LINE__, "platform_created");
        lnv_platform_caps(app->platform, &caps);
        if (!caps.windows) {
            r = lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                 "%s: the %s platform backend cannot create windows (App needs SDL3 in this phase)", fn,
                                 caps.backend_name);
        }
    }
    if (r == LNV_OK) r = lnv_gpu_device_create(ctx, desc->gpu, &app->device);
    if (r == LNV_OK) {
        LnvGpuCaps gcaps;
        lnv_context_log(ctx, LNV_LOG_TRACE, "app.startup", __FILE__, __LINE__, "gpu_device_created");
        memset(&gcaps, 0, sizeof(gcaps));
        lnv_gpu_device_caps(app->device, &gcaps);
        if (gcaps.timestamp_queries && lnv_gpu_set_timing(app->device, true) == LNV_OK) {
            app->timing_enabled = true;
        }
    }
    if (r == LNV_OK) r = lnv_platform_set_live_resize_callback(app->platform, lnv_app_live_resize_, app);
    if (r != LNV_OK) {
        lnv_gpu_device_destroy(app->device);
        lnv_platform_destroy(app->platform);
        lnv_free(app->allocator, app->stats_gpu_frame, (size_t)app->stats_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
        lnv_free(app->allocator, app->stats, (size_t)app->stats_cap * sizeof(LnvFrameStats), LNV_ALIGNOF(LnvFrameStats));
        lnv_free(app->allocator, app, sizeof(LnvApp), LNV_ALIGNOF(LnvApp));
        return r;
    }
    lnv_app_update_refresh_(app);
    lnv_context_object_created(ctx);
    *out_app = app;
    return LNV_OK;
}

void lnv_app_destroy(LnvApp *app)
{
    LnvContext *ctx;
    if (app == NULL) return;
    ctx = app->ctx;
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        (void)lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD, "lnv_app_destroy: called from a thread that does not own the app");
        return;
    }
    if (app->depth != 0) {
        (void)lnv_context_fail(ctx, LNV_ERR_PRECONDITION, "lnv_app_destroy: called from inside a callback");
        return;
    }
    (void)lnv_platform_set_live_resize_callback(app->platform, NULL, NULL);
    while (app->windows != NULL) {
        if (!app->windows->dead) {
            LNV_LOG_ERRORF(ctx, "app", "leak: window %u was not destroyed before its app", (unsigned)app->windows->id);
        }
        lnv_window_free_(app->windows);
    }
    lnv_gpu_device_destroy(app->device);
    lnv_platform_destroy(app->platform);
    lnv_free(app->allocator, app->stats_gpu_frame, (size_t)app->stats_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    lnv_free(app->allocator, app->stats, (size_t)app->stats_cap * sizeof(LnvFrameStats), LNV_ALIGNOF(LnvFrameStats));
    lnv_free(app->allocator, app, sizeof(LnvApp), LNV_ALIGNOF(LnvApp));
    lnv_context_object_destroyed(ctx);
}

LnvContext *lnv_app_context(const LnvApp *app) { return app != NULL ? app->ctx : NULL; }
LnvPlatform *lnv_app_platform(const LnvApp *app) { return app != NULL ? app->platform : NULL; }
LnvGpuDevice *lnv_app_device(const LnvApp *app) { return app != NULL ? app->device : NULL; }

void lnv_app_counters(const LnvApp *app, LnvAppCounters *out_counters)
{
    LNV_VERIFY_ARG_VOID(app != NULL && out_counters != NULL);
    *out_counters = app->counters;
}

/* ==== Frame statistics ============================================================================ */

uint32_t lnv_app_frame_stats(const LnvApp *app, LnvFrameStats *out, uint32_t max)
{
    uint32_t n, first, i;
    LNV_VERIFY_ARG_RET(app != NULL && (out != NULL || max == 0), 0);
    if (lnv_app_enter_(app, "lnv_app_frame_stats") != LNV_OK) return 0;
    n = app->stats_count < max ? app->stats_count : max;
    /* the newest n, oldest first: they end just before stats_head */
    first = (app->stats_head + app->stats_cap - n) % (app->stats_cap != 0 ? app->stats_cap : 1u);
    for (i = 0; i < n; ++i) out[i] = app->stats[(first + i) % app->stats_cap];
    return n;
}

static FILE *lnv_app_open_write_(const LnvApp *app, const char *path)
{
#if defined(_WIN32)
    wchar_t wide[1024];
    size_t wlen = 0;
    FILE *f = NULL;
    size_t len = strlen(path);
    if (lnv_utf8_to_utf16(path, len, NULL, 0, &wlen) != LNV_OK || wlen + 1u > LNV_ARRAY_COUNT(wide)) return NULL;
    (void)lnv_utf8_to_utf16(path, len, (uint16_t *)wide, wlen, &wlen);
    wide[wlen] = 0;
    LNV_UNUSED(app);
    if (_wfopen_s(&f, wide, L"wb") != 0) return NULL;
    return f;
#else
    LNV_UNUSED(app);
    return fopen(path, "wb");
#endif
}

LnvResult lnv_app_write_frame_stats_csv(const LnvApp *app, const char *path)
{
    static const char fn[] = "lnv_app_write_frame_stats_csv";
    FILE *f;
    uint32_t i, first;
    bool ok;
    LNV_VERIFY_ARG(app != NULL && path != NULL && path[0] != '\0');
    if (lnv_app_enter_(app, fn) != LNV_OK) return LNV_ERR_WRONG_THREAD;
    f = lnv_app_open_write_(app, path);
    if (f == NULL) return lnv_context_fail(app->ctx, LNV_ERR_IO, "%s: cannot open '%s' for writing", fn, path);
    ok = fputs("window_id,frame,live_resize,t_wait_end_ns,t_input_ns,t_record_begin_ns,t_record_end_ns,"
               "t_submit_end_ns,t_present_end_ns,t_present_predicted_ns,gpu_time_ns\n", f) >= 0;
    first = (app->stats_head + app->stats_cap - app->stats_count) % (app->stats_cap != 0 ? app->stats_cap : 1u);
    for (i = 0; ok && i < app->stats_count; ++i) {
        const LnvFrameStats *s = &app->stats[(first + i) % app->stats_cap];
        ok = fprintf(f, "%u,%llu,%u,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld\n", (unsigned)s->window_id,
                     (unsigned long long)s->frame_number, (unsigned)((s->flags & LNV_FRAME_STATS_LIVE_RESIZE) != 0),
                     (long long)s->t_wait_end_ns, (long long)s->t_input_ns, (long long)s->t_record_begin_ns,
                     (long long)s->t_record_end_ns, (long long)s->t_submit_end_ns, (long long)s->t_present_end_ns,
                     (long long)s->t_present_predicted_ns, (long long)s->gpu_time_ns) > 0;
    }
    if (fclose(f) != 0) ok = false;
    if (!ok) return lnv_context_fail(app->ctx, LNV_ERR_IO, "%s: writing '%s' failed", fn, path);
    return LNV_OK;
}

/* ==== Windows ===================================================================================== */

LnvResult lnv_window_create(LnvApp *app, const LnvWindowDesc *desc, LnvWindow **out_window)
{
    static const char fn[] = "lnv_window_create";
    LnvPlatformWindowDesc pd;
    LnvGpuSwapchainDesc sd;
    LnvWindow *w;
    int32_t pw = 0, ph = 0;
    LnvResult r;
    LNV_VERIFY_ARG(out_window != NULL);
    *out_window = NULL;
    LNV_VERIFY_ARG(app != NULL && desc != NULL);
    r = lnv_app_enter_(app, fn);
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(desc, LnvWindowDesc, user)) {
        return lnv_context_fail(app->ctx, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
    }
    if (desc->frame_mode > LNV_FRAME_CONTINUOUS) {
        return lnv_context_fail(app->ctx, LNV_ERR_INVALID_ARGUMENT, "%s: unknown frame mode %u", fn, (unsigned)desc->frame_mode);
    }
    w = (LnvWindow *)lnv_alloc(app->allocator, sizeof(LnvWindow), LNV_ALIGNOF(LnvWindow));
    if (w == NULL) return lnv_context_fail(app->ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(w, 0, sizeof(*w));
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.title = desc->title;
    pd.width = desc->width;
    pd.height = desc->height;
    pd.flags = desc->flags;
    r = lnv_platform_window_create(app->platform, &pd, &w->pw);
    if (r == LNV_OK) {
        lnv_context_log(app->ctx, LNV_LOG_TRACE, "app.startup", __FILE__, __LINE__, "window_created");
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        r = lnv_platform_window_native_surface(w->pw, &sd.surface);
        lnv_platform_window_pixel_size(w->pw, &pw, &ph);
        sd.width = pw > 0 ? (uint32_t)pw : 1u;
        sd.height = ph > 0 ? (uint32_t)ph : 1u;
        sd.format = desc->format;
        sd.present_mode = desc->present_mode;
        sd.debug_name = desc->title;
        if (r == LNV_OK) r = lnv_gpu_swapchain_create(app->device, &sd, &w->sc);
        if (r == LNV_OK) {
            lnv_context_log(app->ctx, LNV_LOG_TRACE, "app.startup", __FILE__, __LINE__, "swapchain_created");
        }
    }
    if (r != LNV_OK) {
        lnv_platform_window_destroy(w->pw);
        lnv_free(app->allocator, w, sizeof(LnvWindow), LNV_ALIGNOF(LnvWindow));
        return r;
    }
    w->app = app;
    w->id = lnv_platform_window_id(w->pw);
    w->mode = desc->frame_mode;
    w->format = desc->format != LNV_GPU_FORMAT_UNDEFINED ? desc->format : LNV_GPU_FORMAT_BGRA8_UNORM;
    w->user = desc->user;
    w->visible = (desc->flags & LNV_PLATFORM_WINDOW_HIDDEN) == 0;
    w->dirty = true;
    w->next = app->windows;
    app->windows = w;
    lnv_context_object_created(app->ctx);
    *out_window = w;
    return LNV_OK;
}

void lnv_window_destroy(LnvWindow *window)
{
    LnvApp *app;
    if (window == NULL) return;
    app = window->app;
    if (lnv_context_check_thread(app->ctx) != LNV_OK) {
        (void)lnv_context_fail(app->ctx, LNV_ERR_WRONG_THREAD, "lnv_window_destroy: called from a thread that does not own the app");
        return;
    }
    if (app->depth != 0) {   /* inside a callback: hide now, free at the end of the iteration */
        if (!window->dead) {
            window->dead = true;
            (void)lnv_platform_window_hide(window->pw);
        }
        return;
    }
    lnv_window_free_(window);
}

uint32_t lnv_window_id(const LnvWindow *window) { return window != NULL ? window->id : 0u; }

LnvWindow *lnv_window_from_id(LnvApp *app, uint32_t id)
{
    LNV_VERIFY_ARG_RET(app != NULL, NULL);
    return lnv_app_find_(app, id);
}

LnvPlatformWindow *lnv_window_platform(const LnvWindow *window) { return window != NULL ? window->pw : NULL; }
void *lnv_window_user(const LnvWindow *window) { return window != NULL ? window->user : NULL; }

void lnv_window_request_frame(LnvWindow *window)
{
    LNV_VERIFY_ARG_VOID(window != NULL);
    if (lnv_app_enter_(window->app, "lnv_window_request_frame") != LNV_OK) return;
    window->dirty = true;   /* on this thread the loop is not sleeping: no wake needed */
    window->blocked = false;
}

void lnv_window_set_frame_mode(LnvWindow *window, LnvFrameMode mode)
{
    LNV_VERIFY_ARG_VOID(window != NULL && mode <= LNV_FRAME_CONTINUOUS);
    if (lnv_app_enter_(window->app, "lnv_window_set_frame_mode") != LNV_OK) return;
    window->mode = mode;
    window->dirty = true;
}
