/*
 * Lunivect Android sample app (T7-AND-01 Part 1, RFC-0025).
 * SPDX-License-Identifier: MIT
 *
 * Demonstrates GameActivity entry, Vulkan->GLES3 AUTO fallback, Surface destroy/recreate with
 * GPU device preservation, Pause != Background, multi-touch/key input, and 16 KB ELF alignment.
 */
#include "lunivect/app.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/platform.h"
#include "lunivect/platform_android.h"
#include "lunivect/render2d.h"

#include <android/api-level.h>
#include <android/log.h>
#include <math.h>
#include <string.h>

#define TAG "LunivectAndroidHello"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

typedef struct HelloState {
    LnvRender2D *r2d;
    LnvWindow *main_win;
    LnvGpuDevice *device;
    const char *backend_name;
    bool is_vulkan;
    bool focused;
    bool pointer_down;
    float ptr_x, ptr_y;
    uint32_t touch_count;
    uint32_t key_count;
    uint32_t surf_created;
    uint32_t surf_destroyed;
    uint32_t focus_lost;
    uint32_t focus_gained;
    uint32_t bg_count;
    uint32_t fg_count;
    uint32_t low_mem_count;
    uint32_t insets_count;
    uint32_t text_replace_count;
    bool ime_open;
    uint32_t ori_mode;
    uint64_t frame_count;
} HelloState;

static void hello_log_write(void *user, const LnvLogRecord *rec)
{
    int prio = ANDROID_LOG_INFO;
    LNV_UNUSED(user);
    if (rec == NULL || rec->message == NULL) return;
    if (rec->level >= LNV_LOG_ERROR) prio = ANDROID_LOG_ERROR;
    else if (rec->level >= LNV_LOG_WARN) prio = ANDROID_LOG_WARN;
    else if (rec->level >= LNV_LOG_INFO) prio = ANDROID_LOG_INFO;
    else prio = ANDROID_LOG_DEBUG;
    __android_log_print(prio, TAG, "[LNV/%s] %s", rec->module ? rec->module : "?", rec->message);
}

static bool hello_on_event(void *user, LnvApp *app, const LnvEvent *ev)
{
    HelloState *st = (HelloState *)user;
    LnvPlatform *plat = lnv_app_platform(app);
    switch (ev->type) {
    case LNV_EVENT_SURFACE_CREATED: {
        int32_t pw = 0, ph = 0;
        float sc = 1.0f;
        LnvPlatformWindow *pw_h = (st->main_win != NULL) ? lnv_window_platform(st->main_win) : NULL;
        if (pw_h != NULL) {
            lnv_platform_window_pixel_size(pw_h, &pw, &ph);
            sc = lnv_platform_window_content_scale(pw_h);
        }
        st->surf_created++;
        LOGI("SURFACE_CREATED count=%u dev=%p size=%dx%d scale=%.2f",
             st->surf_created, (void *)st->device, (int)pw, (int)ph, sc);
        return false;
    }
    case LNV_EVENT_SURFACE_DESTROYED: {
        LnvNativeSurface ns;
        LnvPlatformWindow *pw = (st->main_win != NULL) ? lnv_window_platform(st->main_win) : NULL;
        LnvResult rc = LNV_OK;
        st->surf_destroyed++;
        if (pw != NULL) {
            memset(&ns, 0, sizeof(ns));
            rc = lnv_platform_window_native_surface(pw, &ns);
        }
        LOGI("SURFACE_DESTROYED count=%u dev=%p no_surface_rc=%d", st->surf_destroyed, (void *)st->device, (int)rc);
        return false;
    }
    case LNV_EVENT_WINDOW_FOCUS_LOST:
        st->focused = false;
        st->focus_lost++;
        LOGI("FOCUS_LOST count=%u", st->focus_lost);
        return false;
    case LNV_EVENT_WINDOW_FOCUS_GAINED:
        st->focused = true;
        st->focus_gained++;
        LOGI("FOCUS_GAINED count=%u", st->focus_gained);
        return false;
    case LNV_EVENT_WILL_ENTER_BACKGROUND:
        LOGI("WILL_ENTER_BACKGROUND");
        return false;
    case LNV_EVENT_DID_ENTER_BACKGROUND:
        st->bg_count++;
        LOGI("DID_ENTER_BACKGROUND count=%u", st->bg_count);
        return false;
    case LNV_EVENT_WILL_ENTER_FOREGROUND:
        LOGI("WILL_ENTER_FOREGROUND");
        return false;
    case LNV_EVENT_DID_ENTER_FOREGROUND:
        st->fg_count++;
        LOGI("DID_ENTER_FOREGROUND count=%u dev=%p", st->fg_count, (void *)st->device);
        return false;
    case LNV_EVENT_LOW_MEMORY:
        st->low_mem_count++;
        LOGI("LOW_MEMORY level=%u count=%u", (unsigned)ev->u.low_memory.level, st->low_mem_count);
        return false;
    case LNV_EVENT_LOCALE_CHANGED:
        LOGI("LOCALE_CHANGED dir=%d", (int)lnv_platform_default_text_direction(plat));
        return false;
    case LNV_EVENT_THEME_CHANGED:
        LOGI("THEME_CHANGED theme=%d", (int)lnv_platform_system_theme(plat));
        return false;
    case LNV_EVENT_SYSTEM_PREFS_CHANGED: {
        LnvSystemPrefs sp = lnv_system_prefs_default();
        LnvResult spr = lnv_platform_system_prefs(plat, &sp);
        LOGI("SYSTEM_PREFS_CHANGED rc=%d theme=%d known=0x%x hc=%d rm=%d",
             (int)spr, (int)sp.theme, (unsigned)sp.known_mask,
             sp.high_contrast ? 1 : 0, sp.reduced_motion ? 1 : 0);
        return false;
    }
    case LNV_EVENT_INSETS_CHANGED: {
        LnvPlatformWindow *pw = (st->main_win != NULL) ? lnv_window_platform(st->main_win) : NULL;
        LnvWindowInsets in = lnv_window_insets_default();
        st->insets_count++;
        if (pw != NULL && lnv_platform_window_get_insets(pw, &in) == LNV_OK) {
            LOGI("INSETS_CHANGED count=%u safe=(%.1f,%.1f,%.1f,%.1f) ime=(%.1f,%.1f,%.1f,%.1f vis=%d) gest=(%.1f,%.1f,%.1f)",
                 st->insets_count, in.safe_left, in.safe_top, in.safe_right, in.safe_bottom,
                 in.ime_left, in.ime_top, in.ime_right, in.ime_bottom, in.ime_visible ? 1 : 0,
                 in.gesture_left, in.gesture_right, in.gesture_bottom);
        }
        return false;
    }
    case LNV_EVENT_TEXT_REPLACE:
        st->text_replace_count++;
        LOGI("TEXT_REPLACE count=%u rev=%llu range=[%u,%u) sel=[%u,%u) comp=[%d,%d) text='%s'",
             st->text_replace_count, (unsigned long long)ev->u.text_replace.revision,
             ev->u.text_replace.replace_start, ev->u.text_replace.replace_end,
             ev->u.text_replace.selection_start, ev->u.text_replace.selection_end,
             ev->u.text_replace.composing_start, ev->u.text_replace.composing_end,
             ev->u.text_replace.text != NULL ? ev->u.text_replace.text : "");
        return false;
    case LNV_EVENT_TEXT_EDITING:
        LOGI("TEXT_EDITING cursor=%d sel_len=%d text='%s'",
             ev->u.editing.cursor, ev->u.editing.selection_length,
             ev->u.editing.text != NULL ? ev->u.editing.text : "");
        return false;
    case LNV_EVENT_TEXT_INPUT:
        LOGI("TEXT_INPUT text='%s'", ev->u.text.text != NULL ? ev->u.text.text : "");
        return false;
    case LNV_EVENT_POINTER_DOWN: {
        LnvPlatformWindow *pw = (st->main_win != NULL) ? lnv_window_platform(st->main_win) : NULL;
        st->pointer_down = true;
        st->ptr_x = ev->u.pointer.x;
        st->ptr_y = ev->u.pointer.y;
        st->touch_count++;
        LOGI("TOUCH type=down ptr=%llu x=%.1f y=%.1f total=%u",
             (unsigned long long)ev->u.pointer.pointer_id, st->ptr_x, st->ptr_y, st->touch_count);
        /* Top button strip (y in [240, 310] DIP): IME | HAPTIC | ORIENTATION. */
        if (pw != NULL && st->ptr_y >= 240.0f && st->ptr_y <= 310.0f) {
            if (st->ptr_x >= 24.0f && st->ptr_x < 144.0f) {
                LnvTextInputConfig cfg = lnv_text_input_config_default();
                st->ime_open = !st->ime_open;
                cfg.enabled = st->ime_open;
                cfg.kind = LNV_TEXT_INPUT_DEFAULT;
                cfg.action = LNV_TEXT_ACTION_DONE;
                cfg.caret_dip = lnv_rect(40.0f, 250.0f, 2.0f, 24.0f);
                cfg.mirror_utf8 = "hi";
                cfg.mirror_len = 2u;
                cfg.selection_start = 2u;
                cfg.selection_end = 2u;
                cfg.revision = 1ull;
                LOGI("IME_TOGGLE enabled=%d rc=%d", st->ime_open ? 1 : 0,
                     (int)lnv_platform_window_set_text_input_ex(pw, &cfg));
            } else if (st->ptr_x >= 156.0f && st->ptr_x < 276.0f) {
                LOGI("HAPTIC rc=%d", (int)lnv_platform_window_trigger_haptic(pw, LNV_HAPTIC_MEDIUM));
            } else if (st->ptr_x >= 288.0f && st->ptr_x < 408.0f) {
                static const LnvScreenOrientation k_oris[] = {
                    LNV_ORIENTATION_LANDSCAPE, LNV_ORIENTATION_PORTRAIT, LNV_ORIENTATION_UNSPECIFIED
                };
                LnvScreenOrientation o = k_oris[st->ori_mode % 3u];
                st->ori_mode++;
                LOGI("ORIENTATION ori=%u rc=%d", (unsigned)o,
                     (int)lnv_platform_window_set_preferred_orientation(pw, o));
            }
        }
        return false;
    }
    case LNV_EVENT_POINTER_MOVE:
        st->ptr_x = ev->u.pointer.x;
        st->ptr_y = ev->u.pointer.y;
        return false;
    case LNV_EVENT_POINTER_UP:
        st->pointer_down = false;
        st->ptr_x = ev->u.pointer.x;
        st->ptr_y = ev->u.pointer.y;
        LOGI("TOUCH type=up ptr=%llu x=%.1f y=%.1f total=%u",
             (unsigned long long)ev->u.pointer.pointer_id, st->ptr_x, st->ptr_y, st->touch_count);
        return false;
    case LNV_EVENT_POINTER_CANCEL:
        st->pointer_down = false;
        LOGI("TOUCH type=cancel ptr=%llu", (unsigned long long)ev->u.pointer.pointer_id);
        return false;
    case LNV_EVENT_KEY_DOWN:
        st->key_count++;
        LOGI("KEY type=down key=%u sc=%u total=%u",
             (unsigned)ev->u.key.key, (unsigned)ev->u.key.scancode, st->key_count);
        return false;
    case LNV_EVENT_KEY_UP:
        LOGI("KEY type=up key=%u sc=%u total=%u",
             (unsigned)ev->u.key.key, (unsigned)ev->u.key.scancode, st->key_count);
        return false;
    case LNV_EVENT_TERMINATING:
        LOGI("TERMINATING plat=%p frames=%llu", (void *)plat, (unsigned long long)st->frame_count);
        return false;
    default:
        return false;
    }
}

static bool hello_on_frame(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    HelloState *st = (HelloState *)user;
    LnvRender2DTarget rt;
    LnvCanvas *cv = NULL;
    float w_dip, h_dip, pulse, bar_w;
    LnvColor8 bg, stripe, pulse_col, touch_col;
    LnvPaint p_stripe, p_card, p_pulse, p_touch, p_tk, p_kk;
    LNV_UNUSED(app);

    if (st->r2d == NULL) return false;
    st->frame_count++;
    if (st->frame_count == 1u || (st->frame_count % 60u) == 0u) {
        LOGI("HEARTBEAT frame=%llu backend=%s size=%ux%u scale=%.2f",
             (unsigned long long)st->frame_count, st->backend_name,
             (unsigned)fr->width, (unsigned)fr->height, fr->scale);
    }

    w_dip = (fr->scale > 0.0f) ? (float)fr->width / fr->scale : (float)fr->width;
    h_dip = (fr->scale > 0.0f) ? (float)fr->height / fr->scale : (float)fr->height;
    LNV_UNUSED(h_dip);
    pulse = 0.5f + 0.5f * sinf((float)st->frame_count * 0.06f);

    bg = st->focused ? lnv_color8(20u, 26u, 36u, 255u) : lnv_color8(36u, 26u, 30u, 255u);
    stripe = st->is_vulkan ? lnv_color8(46u, 166u, 250u, 255u) : lnv_color8(250u, 163u, 41u, 255u);
    pulse_col = lnv_color8((uint8_t)(51.0f + 64.0f * pulse), 199u, 122u, 255u);
    touch_col = st->pointer_down ? lnv_color8(255u, 235u, 64u, 255u) : lnv_color8(217u, 224u, 242u, 217u);
    p_stripe = lnv_paint_solid(stripe);
    p_card = lnv_paint_solid(lnv_color8(36u, 46u, 61u, 255u));
    p_pulse = lnv_paint_solid(pulse_col);
    p_touch = lnv_paint_solid(touch_col);
    p_tk = lnv_paint_solid(lnv_color8(242u, 115u, 89u, 255u));
    p_kk = lnv_paint_solid(lnv_color8(166u, 128u, 245u, 255u));

    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = fr->target;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = bg;
    rt.content_scale = fr->scale;
    rt.time_ns = fr->present_time_ns;

    if (lnv_render2d_begin(st->r2d, &rt, &cv) == LNV_OK) {
        /* Top status stripe: blue = Vulkan, amber = GLES3 fallback. */
        lnv_canvas_fill_rect(cv, lnv_rect(0.0f, 0.0f, w_dip, 28.0f), &p_stripe);
        /* Animated heartbeat card. */
        lnv_canvas_fill_rounded_rect(cv, lnv_rect(24.0f, 64.0f, w_dip - 48.0f, 80.0f),
                                     lnv_corner_radii(12.0f), &p_card);
        bar_w = (w_dip - 80.0f) * (0.15f + 0.85f * pulse);
        lnv_canvas_fill_rounded_rect(cv, lnv_rect(40.0f, 92.0f, bar_w, 24.0f),
                                     lnv_corner_radii(8.0f), &p_pulse);
        /* Touch/key counter strips. */
        lnv_canvas_fill_rounded_rect(cv, lnv_rect(24.0f, 168.0f, (float)((st->touch_count % 20u) + 1u) * 16.0f, 20.0f),
                                     lnv_corner_radii(6.0f), &p_tk);
        lnv_canvas_fill_rounded_rect(cv, lnv_rect(24.0f, 200.0f, (float)((st->key_count % 20u) + 1u) * 16.0f, 20.0f),
                                     lnv_corner_radii(6.0f), &p_kk);
        /* Part 2 control buttons: IME (green/blue), HAPTIC (amber), ORIENTATION (purple). */
        {
            LnvPaint b_ime = lnv_paint_solid(st->ime_open ? lnv_color8(46u, 199u, 122u, 255u) : lnv_color8(60u, 120u, 220u, 255u));
            LnvPaint b_hap = lnv_paint_solid(lnv_color8(235u, 150u, 45u, 255u));
            LnvPaint b_ori = lnv_paint_solid(lnv_color8(145u, 95u, 230u, 255u));
            lnv_canvas_fill_rounded_rect(cv, lnv_rect(24.0f, 240.0f, 120.0f, 70.0f), lnv_corner_radii(10.0f), &b_ime);
            lnv_canvas_fill_rounded_rect(cv, lnv_rect(156.0f, 240.0f, 120.0f, 70.0f), lnv_corner_radii(10.0f), &b_hap);
            lnv_canvas_fill_rounded_rect(cv, lnv_rect(288.0f, 240.0f, 120.0f, 70.0f), lnv_corner_radii(10.0f), &b_ori);
        }
        /* Pointer indicator tracking latest touch/mouse DIP coordinates. */
        if (st->touch_count > 0u) {
            lnv_canvas_fill_rounded_rect(cv, lnv_rect(st->ptr_x - 28.0f, st->ptr_y - 28.0f, 56.0f, 56.0f),
                                         lnv_corner_radii(14.0f), &p_touch);
        }
        (void)lnv_render2d_end(st->r2d, cv, fr->cmd);
    }
    return true;
}

void lnv_android_main(void *game_activity, const void *saved_state, size_t saved_state_size)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvLogSink log_sink = lnv_log_sink_init();
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvResult run_rc;
    LnvAppDesc ad;
    LnvGpuDeviceDesc gd;
    LnvWindowDesc wd;
    LnvWindow *win2 = NULL;
    LnvResult second_rc;
    LnvGpuBackend backend;
    LnvGpuCaps caps;
    HelloState st;
    char data_dir[512];
    size_t data_len = 0u;
    LnvResult dir_rc;

    LNV_UNUSED(game_activity);
    LNV_UNUSED(saved_state);
    LNV_UNUSED(saved_state_size);

    memset(&st, 0, sizeof(st));
    st.focused = true;
    st.backend_name = "unknown";

    log_sink.write = hello_log_write;
    log_sink.min_level = LNV_LOG_INFO;
    cd.log = &log_sink;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) {
        LOGI("FATAL lnv_context_create failed");
        return;
    }

    ad = lnv_app_desc_default();
    gd = lnv_gpu_device_desc_default();
    gd.backend = LNV_GPU_BACKEND_AUTO;
    ad.app_name = "Lunivect Android Hello";
    ad.gpu = &gd;
    ad.callbacks.event = hello_on_event;
    ad.callbacks.frame = hello_on_frame;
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

    dir_rc = lnv_platform_android_app_data_dir(lnv_app_platform(app), data_dir, sizeof(data_dir), &data_len);
    {
        LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
        (void)lnv_platform_caps_ex(lnv_app_platform(app), &cx);
        LOGI("CAPS_EX multi_window=%d window_insets=%d haptics=%d orientation=%d back_intercept=%d",
             cx.multi_window ? 1 : 0, cx.window_insets ? 1 : 0, cx.haptics ? 1 : 0,
             cx.orientation ? 1 : 0, cx.back_intercept ? 1 : 0);
    }
    LOGI("BOOT backend=%s adapter=%s api=%d data_dir_ok=%d data_len=%zu",
         st.backend_name, caps.device_name, android_get_device_api_level(),
         dir_rc == LNV_OK ? 1 : 0, data_len);
    {
        LnvPlatform *p = lnv_app_platform(app);
        LnvStrBuf locs;
        uint32_t loc_n = 0u;
        LnvResult lr;
        LnvSystemPrefs sp = lnv_system_prefs_default();
        LnvResult spr;
        lnv_strbuf_init(&locs, NULL);
        lr = lnv_platform_preferred_locales(p, &locs, &loc_n);
        if (lr == LNV_OK && loc_n > 0u) {
            const char *first = lnv_strbuf_cstr(&locs);
            LOGI("LOCALES rc=%d count=%u first='%s' dir=%d",
                 (int)lr, (unsigned)loc_n, first != NULL ? first : "",
                 (int)lnv_platform_default_text_direction(p));
        } else {
            LOGI("LOCALES rc=%d count=%u dir=%d",
                 (int)lr, (unsigned)loc_n, (int)lnv_platform_default_text_direction(p));
        }
        lnv_strbuf_destroy(&locs);
        spr = lnv_platform_system_prefs(p, &sp);
        LOGI("SYSTEM_PREFS rc=%d theme=%d sys_theme=%d known=0x%x hc=%d rm=%d",
             (int)spr, (int)sp.theme, (int)lnv_platform_system_theme(p),
             (unsigned)sp.known_mask, sp.high_contrast ? 1 : 0, sp.reduced_motion ? 1 : 0);
    }

    if (lnv_render2d_create(st.device, NULL, &st.r2d) != LNV_OK) {
        LOGI("FATAL lnv_render2d_create failed: %s", lnv_context_last_error(ctx));
        lnv_app_destroy(app);
        lnv_context_destroy(ctx);
        return;
    }

    wd = lnv_window_desc_default();
    wd.title = "Lunivect Android Hello";
    wd.width = 400;
    wd.height = 800;
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP; /* desktop hints ignored on mobile */
    wd.frame_mode = LNV_FRAME_CONTINUOUS;
    if (lnv_window_create(app, &wd, &st.main_win) != LNV_OK) {
        LOGI("FATAL lnv_window_create failed: %s", lnv_context_last_error(ctx));
        lnv_render2d_destroy(st.r2d);
        lnv_app_destroy(app);
        lnv_context_destroy(ctx);
        return;
    }

    /* RFC-0025 §4.1: verify second native window returns LNV_ERR_UNSUPPORTED. */
    second_rc = lnv_window_create(app, &wd, &win2);
    LOGI("SECOND_WINDOW_RC=%d (expected %d UNSUPPORTED)", (int)second_rc, (int)LNV_ERR_UNSUPPORTED);

    run_rc = lnv_app_run(app);
    LOGI("RUN_EXIT rc=%d frames=%llu last_err=%s",
         (int)run_rc, (unsigned long long)st.frame_count, lnv_context_last_error(ctx));

    lnv_render2d_destroy(st.r2d);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
}
