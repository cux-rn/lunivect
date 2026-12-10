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
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <ole2.h>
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
    LnvUi *ui;                   /* NULL unless LnvWindowDesc::ui */
    LnvA11yWin32Bridge *a11y;    /* Windows UIA bridge (RFC-0017 §4); NULL when inactive */
    LnvCommand cmd_minimize;
    LnvCommand cmd_maximize;
    LnvCommand cmd_close;
    uint32_t id;
    LnvFrameMode mode;
    LnvGpuFormat format;
    void *user;
    uint64_t frame_number;
    LnvAtomicU32 ui_frame_requested; /* set from any thread by LnvUiHostServices::request_frame */
    int64_t ui_retry_ns; /* B-IDLE backoff deadline after lnv_ui_update failure (0 = healthy) */
    bool ui_error_logged;
    bool dirty;          /* a frame was requested */
    bool animating;      /* the last frame callback asked for another */
    bool visible;
    bool minimized;
    bool blocked;        /* the swapchain could not present (0 x 0): wait for a window event */
    bool dead;           /* destroyed inside a callback: freed at the end of the iteration */
    bool has_hit_test;   /* installed LnvPlatformHitTestFn on pw */
    bool has_a11y_hook;  /* installed LnvPlatformA11yGetObjectFn on pw */
};

struct LnvApp {
    LnvContext *ctx;
    const LnvAllocator *allocator;
    LnvPlatform *platform;
    LnvGpuDevice *device;
    LnvRender2D *render2d;       /* created lazily with the first UI window */
    LnvTextEngine *text_engine;  /* created lazily with the first UI window */
    LnvTheme *user_theme;        /* retained explicit app theme; NULL = follow system */
    LnvTheme *sys_theme;         /* built-in Light/Dark theme when user_theme == NULL */
    LnvBuiltinThemeOptions theme_options;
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
    bool ole_initialized;         /* Windows: paired OleUninitialize on destroy */
    bool com_is_sta;              /* Windows: UI thread is COM STA (required for UIA, RFC-0017 §4.2) */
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

static bool lnv_app_wants_frame_(const LnvWindow *w, int64_t now_ns)
{
    if (w->dead || !w->visible || w->minimized || w->blocked) return false;
    if (w->ui_retry_ns > 0) return now_ns >= w->ui_retry_ns;
    if (w->dirty || w->animating || w->mode == LNV_FRAME_CONTINUOUS) return true;
    if (lnv_atomic_load_u32(&w->ui_frame_requested, LNV_ORDER_ACQUIRE) != 0u) return true;
    if (w->ui != NULL) {
        int64_t dl = INT64_MAX;
        if (lnv_ui_needs_frame(w->ui, &dl)) return true;
        if (dl < INT64_MAX && dl <= now_ns) return true;
    }
    return false;
}

static int64_t lnv_app_earliest_ui_deadline_(const LnvApp *app)
{
    int64_t earliest = INT64_MAX;
    const LnvWindow *w;
    for (w = app->windows; w != NULL; w = w->next) {
        int64_t dl = INT64_MAX;
        if (w->dead || !w->visible || w->minimized || w->blocked || w->ui == NULL) continue;
        if (w->ui_retry_ns > 0) {
            if (w->ui_retry_ns < earliest) earliest = w->ui_retry_ns;
            continue;
        }
        if (lnv_ui_needs_frame(w->ui, &dl)) return 0;
        if (dl < earliest) earliest = dl;
    }
    return earliest;
}

static LnvTheme *lnv_app_active_theme_(const LnvApp *app)
{
    return app->user_theme != NULL ? app->user_theme : app->sys_theme;
}

static LnvColor8 lnv_app_window_bg_(const LnvApp *app)
{
    LnvTheme *th = lnv_app_active_theme_(app);
    LnvValue v;
    if (th != NULL && lnv_theme_token(th, "window.background", &v) == LNV_OK && v.type == LNV_VALUE_COLOR) {
        return v.u.color;
    }
    return lnv_color8(246u, 247u, 249u, 255u);
}

static LnvResult lnv_app_refresh_sys_theme_(LnvApp *app)
{
    LnvSystemTheme st = lnv_platform_system_theme(app->platform);
    LnvBuiltinTheme bt = (st == LNV_THEME_DARK) ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT;
    LnvTheme *nt = NULL;
    LnvResult r = lnv_theme_create_builtin(app->ctx, bt, &app->theme_options, &nt);
    if (r != LNV_OK) return r;
    lnv_theme_release(app->sys_theme);
    app->sys_theme = nt;
    return LNV_OK;
}

static LnvResult lnv_app_apply_theme_to_windows_(LnvApp *app)
{
    LnvTheme *th = lnv_app_active_theme_(app);
    LnvWindow *w;
    LnvResult first_err = LNV_OK;
    for (w = app->windows; w != NULL; w = w->next) {
        if (!w->dead && w->ui != NULL) {
            LnvResult r = lnv_ui_set_theme(w->ui, th);
            if (r != LNV_OK && first_err == LNV_OK) first_err = r;
            w->dirty = true;
        }
    }
    return first_err;
}

static LnvResult lnv_app_ensure_ui_subsystems_(LnvApp *app)
{
    LnvResult r;
    if (app->text_engine == NULL) {
        r = lnv_text_engine_create(app->ctx, NULL, &app->text_engine);
        if (r != LNV_OK) return r;
    }
    if (app->render2d == NULL) {
        r = lnv_render2d_create(app->device, NULL, &app->render2d);
        if (r != LNV_OK) return r;
    }
    if (app->user_theme == NULL && app->sys_theme == NULL) {
        r = lnv_app_refresh_sys_theme_(app);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

/* ==== UI Host Services, Window Commands & Custom Chrome Hit-Test (RFC-0011 §15.1–§15.2) ========= */

static void lnv_app_handle_event_(LnvApp *app, const LnvEvent *ev);

static LnvResult lnv_app_host_set_clipboard_(void *user, const char *utf8)
{
    LnvWindow *w = (LnvWindow *)user;
    if (w == NULL || w->app == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return lnv_platform_clipboard_set_text(w->app->platform, utf8);
}

static LnvResult lnv_app_host_get_clipboard_(void *user, LnvStrBuf *out)
{
    LnvWindow *w = (LnvWindow *)user;
    if (w == NULL || w->app == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return lnv_platform_clipboard_get_text(w->app->platform, out);
}

static LnvResult lnv_app_host_set_cursor_(void *user, LnvSystemCursor cursor)
{
    LnvWindow *w = (LnvWindow *)user;
    if (w == NULL || w->pw == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return lnv_platform_window_set_cursor(w->pw, cursor);
}

static LnvResult lnv_app_host_set_text_input_(void *user, bool enabled, LnvRect caret)
{
    LnvWindow *w = (LnvWindow *)user;
    if (w == NULL || w->pw == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return lnv_platform_window_set_text_input(w->pw, enabled, caret);
}

static LnvResult lnv_app_host_open_url_(void *user, const char *url)
{
    LnvWindow *w = (LnvWindow *)user;
    if (w == NULL || w->app == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return lnv_platform_open_url(w->app->platform, url);
}

static void lnv_app_host_request_frame_(void *user)
{
    LnvWindow *w = (LnvWindow *)user;
    if (w == NULL || w->app == NULL) return;
    lnv_atomic_store_u32(&w->ui_frame_requested, 1u, LNV_ORDER_RELEASE);
    lnv_app_wake(w->app);
}

static LnvWindowHit lnv_app_chrome_hit_test_(void *user, uint32_t window_id, float x_dip, float y_dip)
{
    LnvWindow *w = (LnvWindow *)user;
    LNV_UNUSED(window_id);
    if (w == NULL || w->dead || w->ui == NULL) return LNV_WINDOW_HIT_CLIENT;
    return lnv_ui_window_hit_test(w->ui, lnv_vec2(x_dip, y_dip));
}

static void lnv_app_cmd_minimize_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LnvWindow *w = (LnvWindow *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    if (w != NULL && !w->dead && w->pw != NULL) {
        (void)lnv_platform_window_minimize(w->pw);
    }
}

static void lnv_app_cmd_maximize_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LnvWindow *w = (LnvWindow *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    if (w != NULL && !w->dead && w->pw != NULL) {
        if (lnv_platform_window_is_maximized(w->pw)) {
            (void)lnv_platform_window_restore(w->pw);
        } else {
            (void)lnv_platform_window_maximize(w->pw);
        }
    }
}

static void lnv_app_cmd_close_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LnvWindow *w = (LnvWindow *)user;
    LnvEvent ev;
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    if (w == NULL || w->dead || w->app == NULL) return;
    /* RFC-0011 §15.2: route through WINDOW_CLOSE_REQUESTED so callbacks.event may veto it. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED;
    ev.window_id = w->id;
    ev.timestamp_ns = lnv_time_now_ns();
    lnv_app_handle_event_(w->app, &ev);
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
    if (ev->type == LNV_EVENT_THEME_CHANGED && app->user_theme == NULL && app->render2d != NULL) {
        if (lnv_app_refresh_sys_theme_(app) == LNV_OK) {
            (void)lnv_app_apply_theme_to_windows_(app);
        }
    }
    if (app->cb.event != NULL) {
        app->depth++;
        handled = app->cb.event(app->cb.user, app, ev);
        app->depth--;
    }
    if (handled) return;
    /* Forward unhandled events to window UI (window_id == 0 broadcasts to all UI windows, RFC-0011 §15.1). */
    if (ev->window_id != 0u) {
        w = lnv_app_find_(app, ev->window_id);
        if (w != NULL && w->ui != NULL) {
            (void)lnv_ui_push_event(w->ui, ev);
        }
    } else {
        LnvWindow *it;
        for (it = app->windows; it != NULL; it = it->next) {
            if (!it->dead && it->ui != NULL) {
                (void)lnv_ui_push_event(it->ui, ev);
            }
        }
    }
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
            if (!w->dead && w->ui != NULL) lnv_ui_invalidate(w->ui);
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
    int32_t pw = 0, ph = 0, dw = 0, dh = 0;
    float scale;
    int64_t present_time_ns = t_wait_end + app->refresh_ns;   /* 09 §4, third source; see RFC-0003 */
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
    scale = lnv_platform_window_content_scale(w->pw);
    if (scale <= 0.0f) scale = 1.0f;
    lnv_platform_window_size(w->pw, &dw, &dh);
    if (dw <= 0) dw = (int32_t)((float)pw / scale + 0.5f);
    if (dh <= 0) dh = (int32_t)((float)ph / scale + 0.5f);

    /* Update UI outside the GPU frame so commands (e.g. window.close/minimize/maximize) and callbacks
     * never run while a GPU frame is open (RFC-0011 §15.1–§15.2). */
    if (w->ui != NULL) {
        LnvUiFrameInfo ufi;
        lnv_atomic_store_u32(&w->ui_frame_requested, 0u, LNV_ORDER_RELEASE);
        memset(&ufi, 0, sizeof(ufi));
        ufi.size = (uint32_t)sizeof(ufi);
        ufi.width = (float)dw;
        ufi.height = (float)dh;
        ufi.content_scale = scale;
        ufi.time_ns = present_time_ns;
        app->depth++;
        r = lnv_ui_begin_frame(w->ui, &ufi);
        if (r == LNV_OK) r = lnv_ui_update(w->ui);
        app->depth--;
        if (r != LNV_OK) {
            /* Log once and back off per B-IDLE instead of spinning on persistent UI failure (PR #89 follow-up). */
            if (!w->ui_error_logged) {
                LNV_LOG_ERRORF(app->ctx, "app", "UI update failed on window %u (%s); backing off",
                               (unsigned)w->id, lnv_result_name(r));
                w->ui_error_logged = true;
            }
            w->ui_retry_ns = lnv_time_now_ns() + LNV_APP_RETRY_NS;
            return LNV_OK;
        }
        w->ui_retry_ns = 0;
        w->ui_error_logged = false;
        if (w->dead || !w->visible || w->minimized) {
            w->dirty = false;
            return LNV_OK;
        }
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
        fr.scale = scale;
        fr.frame_number = w->frame_number;
        fr.refresh_interval_ns = app->refresh_ns;
        fr.present_time_ns = present_time_ns;
        fr.live_resize = live;
        st.window_id = w->id;
        st.flags = live ? LNV_FRAME_STATS_LIVE_RESIZE : 0u;
        st.frame_number = w->frame_number;
        st.t_wait_end_ns = t_wait_end;
        st.t_input_ns = t_input;
        st.t_present_predicted_ns = fr.present_time_ns;
        st.t_record_begin_ns = lnv_time_now_ns();
        if (app->cb.frame != NULL) {
            app->depth++;
            again = app->cb.frame(app->cb.user, app, &fr);
            app->depth--;
        }
        if (w->ui != NULL && app->render2d != NULL) {
            LnvRender2DTarget rt;
            LnvCanvas *canvas = NULL;
            memset(&rt, 0, sizeof(rt));
            rt.size = (uint32_t)sizeof(rt);
            rt.texture = target;
            rt.load = app->cb.frame != NULL ? LNV_GPU_LOAD_LOAD : LNV_GPU_LOAD_CLEAR;
            rt.clear_color = lnv_app_window_bg_(app);
            rt.content_scale = scale;
            rt.time_ns = present_time_ns;
            r = lnv_render2d_begin(app->render2d, &rt, &canvas);
            if (r == LNV_OK) {
                LnvResult dr;
                app->depth++;
                dr = lnv_ui_draw(w->ui, canvas);
                app->depth--;
                r = lnv_render2d_end(app->render2d, canvas, cmd);
                if (r == LNV_OK) r = dr;
            }
        }
        st.t_record_end_ns = lnv_time_now_ns();
        r2 = lnv_gpu_submit(app->device, cmd);   /* the callback's recording error, if any (logged) */
        if (r == LNV_OK || r2 == LNV_ERR_DEVICE_LOST) r = r2;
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
    if (w->has_a11y_hook && w->pw != NULL) {
        (void)lnv_platform_window_set_a11y_get_object(w->pw, NULL, NULL);
        w->has_a11y_hook = false;
    }
    if (w->a11y != NULL) {
        /* RFC-0017 §4.2 #6: disconnect all UIA providers before destroying LnvUi and HWND. */
        lnv_a11y_win32_destroy(w->a11y);
        w->a11y = NULL;
    }
    if (w->has_hit_test && w->pw != NULL) {
        (void)lnv_platform_window_set_hit_test(w->pw, NULL, NULL);
        w->has_hit_test = false;
    }
    if (w->ui != NULL) {
        /* Destroy window UI before swapchain and platform window (RFC-0011 §15.1). */
        lnv_ui_destroy(w->ui);
        w->ui = NULL;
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
    t_wait_end = lnv_time_now_ns();
    if (!app->lost && app->fatal == LNV_OK) {
        for (w = app->windows; w != NULL; w = w->next) {
            if (!lnv_app_wants_frame_(w, t_wait_end)) continue;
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
        int64_t ui_dl = lnv_app_earliest_ui_deadline_(app);
        if (ui_dl < INT64_MAX) {
            timeout = ui_dl - t_wait_end;
            if (timeout < 0) timeout = 0;
        }
        if (app->lost) {
            int64_t rec_t = app->next_recovery_ns - t_wait_end;
            if (rec_t < 0) rec_t = 0;
            if (timeout < 0 || rec_t < timeout) timeout = rec_t;
        }
        if (lnv_platform_wait_event(app->platform, timeout, &ev)) lnv_app_handle_event_(app, &ev);
        app->counters.wakeups++;
        t_wait_end = lnv_time_now_ns();
    }
    /* 2. sample input */
    lnv_app_drain_events_(app);
    t_input = lnv_time_now_ns();
    /* 3. render */
    if (!app->lost && app->fatal == LNV_OK) {
        for (w = app->windows; w != NULL; w = w->next) {
            if (!lnv_app_wants_frame_(w, t_input)) continue;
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
    app = (LnvApp *)lnv_alloc(lnv_context_allocator(ctx), sizeof(LnvApp), LNV_ALIGNOF(LnvApp));
    if (app == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(app, 0, sizeof(*app));
    app->ctx = ctx;
    app->allocator = lnv_context_allocator(ctx);
    app->cb = desc->callbacks;
    app->theme_options = lnv_builtin_theme_options_default();
    if (LNV_DESC_HAS(desc, LnvAppDesc, theme) && desc->theme != NULL) {
        lnv_theme_retain(desc->theme);
        app->user_theme = desc->theme;
    }
    if (LNV_DESC_HAS(desc, LnvAppDesc, theme_options) && desc->theme_options.size >= sizeof(LnvBuiltinThemeOptions)) {
        app->theme_options = desc->theme_options;
    }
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
#if defined(_WIN32)
    {
        HRESULT hr = OleInitialize(NULL);
        if (hr == S_OK || hr == S_FALSE) {
            app->ole_initialized = true;
            app->com_is_sta = true;
        } else if (hr == RPC_E_CHANGED_MODE) {
            LNV_LOG_WARNF(ctx, "app",
                          "UI thread COM apartment is MTA (RPC_E_CHANGED_MODE); Windows UIA bridge disabled (RFC-0017)");
            app->ole_initialized = false;
            app->com_is_sta = false;
        } else {
            LNV_LOG_WARNF(ctx, "app", "OleInitialize failed (0x%08lx); Windows UIA bridge disabled",
                          (unsigned long)hr);
            app->ole_initialized = false;
            app->com_is_sta = false;
        }
    }
#endif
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
        lnv_theme_release(app->user_theme);
        lnv_theme_release(app->sys_theme);
        lnv_gpu_device_destroy(app->device);
        lnv_platform_destroy(app->platform);
#if defined(_WIN32)
        if (app->ole_initialized) OleUninitialize();
#endif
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
    /* Destroy shared UI subsystems after the last UI window and before GPU device (RFC-0011 §15.1). */
    lnv_theme_release(app->user_theme);
    lnv_theme_release(app->sys_theme);
    if (app->render2d != NULL) lnv_render2d_destroy(app->render2d);
    if (app->text_engine != NULL) lnv_text_engine_destroy(app->text_engine);
    lnv_gpu_device_destroy(app->device);
    lnv_platform_destroy(app->platform);
#if defined(_WIN32)
    if (app->ole_initialized) OleUninitialize();
#endif
    lnv_free(app->allocator, app->stats_gpu_frame, (size_t)app->stats_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    lnv_free(app->allocator, app->stats, (size_t)app->stats_cap * sizeof(LnvFrameStats), LNV_ALIGNOF(LnvFrameStats));
    lnv_free(app->allocator, app, sizeof(LnvApp), LNV_ALIGNOF(LnvApp));
    lnv_context_object_destroyed(ctx);
}

LnvContext *lnv_app_context(const LnvApp *app) { return app != NULL ? app->ctx : NULL; }
LnvPlatform *lnv_app_platform(const LnvApp *app) { return app != NULL ? app->platform : NULL; }
LnvGpuDevice *lnv_app_device(const LnvApp *app) { return app != NULL ? app->device : NULL; }
LnvRender2D *lnv_app_render2d(LnvApp *app) { return app != NULL ? app->render2d : NULL; }
LnvTextEngine *lnv_app_text_engine(LnvApp *app) { return app != NULL ? app->text_engine : NULL; }

LnvResult lnv_app_set_theme(LnvApp *app, LnvTheme *theme)
{
    LnvResult r;
    LNV_VERIFY_ARG(app != NULL);
    r = lnv_app_enter_(app, "lnv_app_set_theme");
    if (r != LNV_OK) return r;
    if (theme != NULL) {
        lnv_theme_retain(theme);
        lnv_theme_release(app->user_theme);
        app->user_theme = theme;
    } else {
        lnv_theme_release(app->user_theme);
        app->user_theme = NULL;
        r = lnv_app_refresh_sys_theme_(app);
        if (r != LNV_OK) return r;
    }
    return lnv_app_apply_theme_to_windows_(app);
}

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

#if defined(_WIN32)
static intptr_t lnv_app_a11y_get_object_(void *user, uint32_t window_id, uintptr_t wparam, intptr_t lparam)
{
    LnvWindow *w = (LnvWindow *)user;
    LNV_UNUSED(window_id);
    if (w == NULL || w->dead || w->a11y == NULL) return 0;
    return lnv_a11y_win32_handle_get_object(w->a11y, wparam, lparam);
}
#endif

LnvResult lnv_window_create(LnvApp *app, const LnvWindowDesc *desc, LnvWindow **out_window)
{
    static const char fn[] = "lnv_window_create";
    LnvPlatformWindowDesc pd;
    LnvGpuSwapchainDesc sd;
    LnvWindow *w;
    int32_t pw = 0, ph = 0;
    bool want_ui;
    LnvResult r;
    memset(&sd, 0, sizeof(sd));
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
    want_ui = LNV_DESC_HAS(desc, LnvWindowDesc, ui) && desc->ui;
    if (!want_ui && app->cb.frame == NULL) {
        return lnv_context_fail(app->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "%s: callbacks.frame is required for windows without ui", fn);
    }
    w = (LnvWindow *)lnv_alloc(app->allocator, sizeof(LnvWindow), LNV_ALIGNOF(LnvWindow));
    if (w == NULL) return lnv_context_fail(app->ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(w, 0, sizeof(*w));
    w->app = app;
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
    if (r == LNV_OK && want_ui) {
        r = lnv_app_ensure_ui_subsystems_(app);
        if (r == LNV_OK) {
            LnvUiHostServices host;
            LnvUiDesc ud = lnv_ui_desc_default();
            memset(&host, 0, sizeof(host));
            host.size = (uint32_t)sizeof(host);
            host.user = w;
            host.set_clipboard_text = lnv_app_host_set_clipboard_;
            host.get_clipboard_text = lnv_app_host_get_clipboard_;
            host.set_cursor = lnv_app_host_set_cursor_;
            host.set_text_input = lnv_app_host_set_text_input_;
            host.open_url = lnv_app_host_open_url_;
            host.request_frame = lnv_app_host_request_frame_;
            ud.render2d = app->render2d;
            ud.text = app->text_engine;
            ud.theme = lnv_app_active_theme_(app);
            ud.host = &host;
            r = lnv_ui_create(app->ctx, &ud, &w->ui);
        }
        if (r == LNV_OK) {
            /* Pre-register the 3 global window commands (RFC-0011 §15.2). */
            LnvCommandDesc cd;
            memset(&cd, 0, sizeof(cd));
            cd.size = (uint32_t)sizeof(cd);
            cd.user = w;
            cd.name = "window.minimize";
            cd.execute = lnv_app_cmd_minimize_;
            r = lnv_ui_command_create(w->ui, &cd, &w->cmd_minimize);
            if (r == LNV_OK) {
                cd.name = "window.maximize";
                cd.execute = lnv_app_cmd_maximize_;
                r = lnv_ui_command_create(w->ui, &cd, &w->cmd_maximize);
            }
            if (r == LNV_OK) {
                cd.name = "window.close";
                cd.execute = lnv_app_cmd_close_;
                r = lnv_ui_command_create(w->ui, &cd, &w->cmd_close);
            }
        }
        if (r == LNV_OK && (desc->flags & LNV_PLATFORM_WINDOW_CUSTOM_CHROME) != 0u) {
            LnvResult hr = lnv_platform_window_set_hit_test(w->pw, lnv_app_chrome_hit_test_, w);
            if (hr == LNV_OK) {
                w->has_hit_test = true;
            } else if (hr == LNV_ERR_UNSUPPORTED) {
                LNV_LOG_INFOF(app->ctx, "app",
                              "custom window chrome hit-test unsupported on this platform; falling back to system chrome");
            } else {
                r = hr;
            }
        }
#if defined(_WIN32)
        if (r == LNV_OK && (desc->flags & LNV_PLATFORM_WINDOW_NO_A11Y) == 0u && app->com_is_sta &&
            sd.surface.kind == LNV_NATIVE_SURFACE_WIN32 && sd.surface.window != NULL) {
            LnvResult ar = lnv_a11y_win32_create(w->ui, sd.surface.window, &w->a11y);
            if (ar == LNV_OK) {
                LnvResult hr = lnv_platform_window_set_a11y_get_object(w->pw, lnv_app_a11y_get_object_, w);
                if (hr == LNV_OK) {
                    w->has_a11y_hook = true;
                } else {
                    LNV_LOG_WARNF(app->ctx, "app",
                                  "lnv_platform_window_set_a11y_get_object failed (%s); Windows UIA disabled",
                                  lnv_result_name(hr));
                    lnv_a11y_win32_destroy(w->a11y);
                    w->a11y = NULL;
                }
            } else if (ar != LNV_ERR_UNSUPPORTED) {
                LNV_LOG_WARNF(app->ctx, "app",
                              "lnv_a11y_win32_create failed (%s); Windows UIA disabled", lnv_result_name(ar));
            }
        }
#endif
    }
    if (r != LNV_OK) {
        if (w->has_a11y_hook && w->pw != NULL) (void)lnv_platform_window_set_a11y_get_object(w->pw, NULL, NULL);
        if (w->a11y != NULL) lnv_a11y_win32_destroy(w->a11y);
        if (w->has_hit_test && w->pw != NULL) (void)lnv_platform_window_set_hit_test(w->pw, NULL, NULL);
        if (w->ui != NULL) lnv_ui_destroy(w->ui);
        if (w->sc != NULL) lnv_gpu_swapchain_destroy(w->sc);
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
LnvUi *lnv_window_ui(const LnvWindow *window) { return window != NULL ? window->ui : NULL; }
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

bool lnv_window_a11y_active(const LnvWindow *window)
{
    return window != NULL && !window->dead && window->a11y != NULL;
}
