/*
 * Lunivect Android Prefab AAR consumer example (RFC-0025 §10.1 item 6).
 * SPDX-License-Identifier: MIT
 *
 * Links ONLY lunivect::lunivect and lunivect::lunivect_android_entry from the AAR via
 * find_package(lunivect), opens an LnvApp window (LNV_GPU_BACKEND_AUTO: Vulkan or GLES3 fallback),
 * renders animated 2D content, handles touch + background/resume, and cleans up on TERMINATING.
 */
#include <android/api-level.h>
#include <android/log.h>
#include <lunivect/app.h>
#include <lunivect/core.h>
#include <lunivect/gpu.h>
#include <lunivect/platform_android.h>
#include <lunivect/render2d.h>
#include <math.h>
#include <string.h>

#define TAG "LunivectAarConsumer"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

typedef struct ConsumerState {
    LnvRender2D *r2d;
    LnvWindow *win;
    LnvGpuDevice *device;
    const char *backend_name;
    bool is_vulkan;
    bool focused;
    bool pointer_down;
    float ptr_x;
    float ptr_y;
    uint32_t touch_count;
    uint32_t surf_created;
    uint32_t surf_destroyed;
    uint32_t bg_count;
    uint32_t fg_count;
    uint64_t frame_count;
} ConsumerState;

static void consumer_log_write(void *user, const LnvLogRecord *rec)
{
    int prio = ANDROID_LOG_INFO;
    LNV_UNUSED(user);
    if (rec == NULL || rec->message == NULL) return;
    if (rec->level >= LNV_LOG_ERROR) prio = ANDROID_LOG_ERROR;
    else if (rec->level >= LNV_LOG_WARN) prio = ANDROID_LOG_WARN;
    __android_log_print(prio, TAG, "[LNV/%s] %s", rec->module ? rec->module : "?", rec->message);
}

static bool consumer_on_event(void *user, LnvApp *app, const LnvEvent *ev)
{
    ConsumerState *st = (ConsumerState *)user;
    LNV_UNUSED(app);
    switch (ev->type) {
    case LNV_EVENT_SURFACE_CREATED: {
        int32_t pw = 0, ph = 0;
        float sc = 1.0f;
        LnvPlatformWindow *pwh = (st->win != NULL) ? lnv_window_platform(st->win) : NULL;
        if (pwh != NULL) {
            lnv_platform_window_pixel_size(pwh, &pw, &ph);
            sc = lnv_platform_window_content_scale(pwh);
        }
        st->surf_created++;
        LOGI("SURFACE_CREATED count=%u size=%dx%d scale=%.2f backend=%s",
             st->surf_created, (int)pw, (int)ph, sc, st->backend_name);
        return false;
    }
    case LNV_EVENT_SURFACE_DESTROYED:
        st->surf_destroyed++;
        LOGI("SURFACE_DESTROYED count=%u dev=%p", st->surf_destroyed, (void *)st->device);
        return false;
    case LNV_EVENT_WINDOW_FOCUS_LOST:
        st->focused = false;
        LOGI("FOCUS_LOST");
        return false;
    case LNV_EVENT_WINDOW_FOCUS_GAINED:
        st->focused = true;
        LOGI("FOCUS_GAINED");
        return false;
    case LNV_EVENT_DID_ENTER_BACKGROUND:
        st->bg_count++;
        LOGI("DID_ENTER_BACKGROUND count=%u", st->bg_count);
        return false;
    case LNV_EVENT_DID_ENTER_FOREGROUND:
        st->fg_count++;
        LOGI("DID_ENTER_FOREGROUND count=%u dev=%p", st->fg_count, (void *)st->device);
        return false;
    case LNV_EVENT_POINTER_DOWN:
        st->pointer_down = true;
        st->ptr_x = ev->u.pointer.x;
        st->ptr_y = ev->u.pointer.y;
        st->touch_count++;
        LOGI("TOUCH type=down x=%.1f y=%.1f total=%u", st->ptr_x, st->ptr_y, st->touch_count);
        return false;
    case LNV_EVENT_POINTER_MOVE:
        st->ptr_x = ev->u.pointer.x;
        st->ptr_y = ev->u.pointer.y;
        return false;
    case LNV_EVENT_POINTER_UP:
        st->pointer_down = false;
        st->ptr_x = ev->u.pointer.x;
        st->ptr_y = ev->u.pointer.y;
        LOGI("TOUCH type=up x=%.1f y=%.1f total=%u", st->ptr_x, st->ptr_y, st->touch_count);
        return false;
    case LNV_EVENT_POINTER_CANCEL:
        st->pointer_down = false;
        LOGI("TOUCH type=cancel");
        return false;
    case LNV_EVENT_TERMINATING:
        LOGI("TERMINATING frames=%llu bg=%u fg=%u touches=%u",
             (unsigned long long)st->frame_count, st->bg_count, st->fg_count, st->touch_count);
        return false;
    default:
        return false;
    }
}

static bool consumer_on_frame(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    ConsumerState *st = (ConsumerState *)user;
    LnvRender2DTarget rt;
    LnvCanvas *cv = NULL;
    float w_dip, pulse, bar_w;
    LnvPaint p_stripe, p_card, p_pulse, p_touch, p_counter;
    LNV_UNUSED(app);

    if (st->r2d == NULL) return false;
    st->frame_count++;
    if (st->frame_count == 1u || (st->frame_count % 60u) == 0u) {
        LOGI("HEARTBEAT frame=%llu backend=%s size=%ux%u scale=%.2f touches=%u bg=%u fg=%u",
             (unsigned long long)st->frame_count, st->backend_name,
             (unsigned)fr->width, (unsigned)fr->height, fr->scale,
             st->touch_count, st->bg_count, st->fg_count);
    }

    w_dip = (fr->scale > 0.0f) ? (float)fr->width / fr->scale : (float)fr->width;
    pulse = 0.5f + 0.5f * sinf((float)st->frame_count * 0.06f);
    p_stripe = lnv_paint_solid(st->is_vulkan ? lnv_color8(46u, 166u, 250u, 255u)
                                             : lnv_color8(250u, 163u, 41u, 255u));
    p_card = lnv_paint_solid(lnv_color8(36u, 46u, 61u, 255u));
    p_pulse = lnv_paint_solid(lnv_color8((uint8_t)(51.0f + 64.0f * pulse), 199u, 122u, 255u));
    p_counter = lnv_paint_solid(lnv_color8(242u, 115u, 89u, 255u));
    p_touch = lnv_paint_solid(st->pointer_down ? lnv_color8(255u, 235u, 64u, 255u)
                                               : lnv_color8(217u, 224u, 242u, 217u));

    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = fr->target;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = st->focused ? lnv_color8(20u, 26u, 36u, 255u) : lnv_color8(36u, 26u, 30u, 255u);
    rt.content_scale = fr->scale;
    rt.time_ns = fr->present_time_ns;

    if (lnv_render2d_begin(st->r2d, &rt, &cv) == LNV_OK) {
        /* Top stripe: blue = Vulkan, amber = GLES3 fallback. */
        lnv_canvas_fill_rect(cv, lnv_rect(0.0f, 0.0f, w_dip, 28.0f), &p_stripe);
        /* Animated progress card. */
        lnv_canvas_fill_rounded_rect(cv, lnv_rect(24.0f, 64.0f, w_dip - 48.0f, 80.0f),
                                     lnv_corner_radii(12.0f), &p_card);
        bar_w = (w_dip - 80.0f) * (0.15f + 0.85f * pulse);
        lnv_canvas_fill_rounded_rect(cv, lnv_rect(40.0f, 92.0f, bar_w, 24.0f),
                                     lnv_corner_radii(8.0f), &p_pulse);
        /* Touch counter bar and latest touch indicator. */
        lnv_canvas_fill_rounded_rect(
            cv, lnv_rect(24.0f, 168.0f, (float)((st->touch_count % 20u) + 1u) * 16.0f, 20.0f),
            lnv_corner_radii(6.0f), &p_counter);
        if (st->touch_count > 0u) {
            lnv_canvas_fill_rounded_rect(
                cv, lnv_rect(st->ptr_x - 28.0f, st->ptr_y - 28.0f, 56.0f, 56.0f),
                lnv_corner_radii(14.0f), &p_touch);
        }
        (void)lnv_render2d_end(st->r2d, cv, fr->cmd);
    }
    return true;
}

void lnv_android_main(void *game_activity, const void *saved_state, size_t saved_state_size)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvLogSink sink = lnv_log_sink_init();
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvAppDesc ad;
    LnvGpuDeviceDesc gd;
    LnvGpuCaps caps;
    LnvGpuBackend backend;
    LnvWindowDesc wd;
    LnvResult run_rc;
    ConsumerState st;

    LNV_UNUSED(game_activity);
    LNV_UNUSED(saved_state);
    LNV_UNUSED(saved_state_size);

    memset(&st, 0, sizeof(st));
    st.focused = true;
    st.backend_name = "unknown";

    sink.write = consumer_log_write;
    sink.min_level = LNV_LOG_INFO;
    cd.log = &sink;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) {
        LOGI("FATAL lnv_context_create failed");
        return;
    }

    ad = lnv_app_desc_default();
    gd = lnv_gpu_device_desc_default();
    gd.backend = LNV_GPU_BACKEND_AUTO;
    ad.app_name = "Lunivect AAR Consumer";
    ad.gpu = &gd;
    ad.callbacks.event = consumer_on_event;
    ad.callbacks.frame = consumer_on_frame;
    ad.callbacks.user = &st;
    if (lnv_app_create(ctx, &ad, &app) != LNV_OK) {
        LOGI("FATAL lnv_app_create failed: %s", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }

    st.device = lnv_app_device(app);
    backend = lnv_gpu_device_backend(st.device);
    memset(&caps, 0, sizeof(caps));
    caps.size = (uint32_t)sizeof(caps);
    (void)lnv_gpu_device_caps(st.device, &caps);
    st.is_vulkan = (backend == LNV_GPU_BACKEND_VULKAN);
    st.backend_name = st.is_vulkan ? "vulkan" : (backend == LNV_GPU_BACKEND_GLES3 ? "gles3" : "other");

    LOGI("BOOT version=0x%x backend=%s adapter=%s api=%d",
         (unsigned)lnv_version(), st.backend_name, caps.device_name, android_get_device_api_level());

    if (lnv_render2d_create(st.device, NULL, &st.r2d) != LNV_OK) {
        LOGI("FATAL lnv_render2d_create failed: %s", lnv_context_last_error(ctx));
        lnv_app_destroy(app);
        lnv_context_destroy(ctx);
        return;
    }

    wd = lnv_window_desc_default();
    wd.title = "Lunivect AAR Consumer";
    wd.width = 400;
    wd.height = 800;
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE;
    wd.frame_mode = LNV_FRAME_CONTINUOUS;
    if (lnv_window_create(app, &wd, &st.win) != LNV_OK) {
        LOGI("FATAL lnv_window_create failed: %s", lnv_context_last_error(ctx));
        lnv_render2d_destroy(st.r2d);
        lnv_app_destroy(app);
        lnv_context_destroy(ctx);
        return;
    }

    run_rc = lnv_app_run(app);
    LOGI("RUN_EXIT rc=%d frames=%llu live=%u last_err=%s",
         (int)run_rc, (unsigned long long)st.frame_count,
         (unsigned)lnv_context_live_objects(ctx), lnv_context_last_error(ctx));

    lnv_render2d_destroy(st.r2d);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
}
