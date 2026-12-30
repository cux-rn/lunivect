/*
 * Lunivect Android sample app (T7-AND-01 Part 1, RFC-0025).
 * SPDX-License-Identifier: MIT
 *
 * Demonstrates GameActivity entry, Vulkan->GLES3 AUTO fallback, Surface destroy/recreate with
 * GPU device preservation, Pause != Background, multi-touch/key input, and 16 KB ELF alignment.
 */
#include "lunivect/app.h"
#include "lunivect/collate.h"
#include "lunivect/core.h"
#include "lunivect/folders.h"
#include "lunivect/gpu.h"
#include "lunivect/platform.h"
#include "lunivect/platform_android.h"
#include "lunivect/render2d.h"
#include "lunivect/text.h"
#include "lunivect/ui.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"

#include "ime_probe.h"

#include <android/api-level.h>
#include <android/log.h>
#include <jni.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TAG "LunivectAndroidHello"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

static volatile int g_ui_mode = 0;
static volatile int g_long_text = 0;
static volatile int g_search_ime = 0;
static uint32_t g_boot_count = 0u;

JNIEXPORT void JNICALL
Java_org_lunivect_hello_HelloActivity_nativeSetUiMode(JNIEnv *env, jclass cls, jboolean enabled)
{
    LNV_UNUSED(env);
    LNV_UNUSED(cls);
    g_ui_mode = enabled ? 1 : 0;
}

JNIEXPORT void JNICALL
Java_org_lunivect_hello_HelloActivity_nativeSetTestFlags(JNIEnv *env, jclass cls,
                                                         jboolean long_text, jboolean search_ime)
{
    LNV_UNUSED(env);
    LNV_UNUSED(cls);
    g_long_text = long_text ? 1 : 0;
    g_search_ime = search_ime ? 1 : 0;
}

typedef struct HelloState {
    bool ui_mode;
    LnvApp *app;
    LnvUi *ui;
    LnvRender2D *r2d;
    LnvWindow *main_win;
    LnvGpuDevice *device;
    const char *backend_name;
    bool is_vulkan;
    bool focused;
    bool pointer_down;
    bool has_back_stack;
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
    uint32_t text_input_count;
    uint32_t text_editing_count;
    uint32_t back_commit_count;
    uint32_t back_consumed_count;
    bool ime_open;
    uint32_t ori_mode;
    uint64_t frame_count;
    LnvNode status_lbl;
    LnvNode back_btn;
    LnvNode combo;
    LnvNode sv;
    LnvNode ta;
    LnvNode tf;
    LnvRect last_tf_wb;
    LnvRect last_ta_wb;
} HelloState;

static void ui_log_geom_(HelloState *st, const char *why)
{
    LnvRect b_back, b_combo, b_sv, b_ta, b_tf;
    LnvValue sv_off;
    float hit_tf_y = -1.0f;
    int32_t pw = 0, ph = 0;
    float sc = 1.0f;
    LnvPlatformWindow *pwh;
    if (!st->ui_mode || st->ui == NULL || st->main_win == NULL) return;
    pwh = lnv_window_platform(st->main_win);
    if (pwh != NULL) {
        lnv_platform_window_pixel_size(pwh, &pw, &ph);
        sc = lnv_platform_window_content_scale(pwh);
    }
    b_back = lnv_node_window_bounds(st->ui, st->back_btn);
    b_combo = lnv_node_window_bounds(st->ui, st->combo);
    b_sv = lnv_node_window_bounds(st->ui, st->sv);
    b_ta = lnv_node_window_bounds(st->ui, st->ta);
    b_tf = lnv_node_window_bounds(st->ui, st->tf);
    memset(&sv_off, 0, sizeof(sv_off));
    (void)lnv_node_get(st->ui, st->sv, LNV_PROP_SCROLL_OFFSET, &sv_off);
    if (b_tf.w > 0.0f && ph > 0 && sc > 0.0f) {
        float h_dip = (float)ph / sc;
        float probe_x = b_tf.x + b_tf.w * 0.5f;
        float y;
        for (y = h_dip - 4.0f; y >= 4.0f; y -= 8.0f) {
            LnvNode hit = lnv_ui_hit_test(st->ui, lnv_vec2(probe_x, y));
            if (hit.id == st->tf.id) {
                hit_tf_y = y;
                break;
            }
        }
    }
    LOGI("UI_GEOM(%s) win=%dx%d sc=%.2f back=(%.1f,%.1f,%.1f,%.1f) combo=(%.1f,%.1f,%.1f,%.1f) "
         "sv=(%.1f,%.1f,%.1f,%.1f,off=%.1f) ta=(%.1f,%.1f,%.1f,%.1f) tf=(%.1f,%.1f,%.1f,%.1f) hit_tf_bot_y=%.1f",
         why, (int)pw, (int)ph, sc,
         b_back.x, b_back.y, b_back.w, b_back.h,
         b_combo.x, b_combo.y, b_combo.w, b_combo.h,
         b_sv.x, b_sv.y, b_sv.w, b_sv.h, sv_off.type == LNV_VALUE_POINT ? sv_off.u.vec2.y : 0.0f,
         b_ta.x, b_ta.y, b_ta.w, b_ta.h,
         b_tf.x, b_tf.y, b_tf.w, b_tf.h, hit_tf_y);
}

static void ui_update_status_(HelloState *st)
{
    char buf[160];
    if (st->ui == NULL || st->status_lbl.id == 0u) return;
    (void)snprintf(buf, sizeof(buf), "boot=%u bs=%d back_c=%u rep=%u inp=%u edt=%u fg=%u bg=%u",
                   g_boot_count, st->has_back_stack ? 1 : 0,
                   st->back_commit_count, st->text_replace_count,
                   st->text_input_count, st->text_editing_count,
                   st->fg_count, st->bg_count);
    (void)lnv_node_set_string(st->ui, st->status_lbl, LNV_PROP_TEXT, buf);
}

static void ui_on_back_btn_click_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    HelloState *st = (HelloState *)user;
    LnvResult rc;
    LNV_UNUSED(ev);
    st->has_back_stack = !st->has_back_stack;
    rc = lnv_app_set_has_back_stack(st->app, st->has_back_stack);
    (void)lnv_node_set_string(ui, st->back_btn, LNV_PROP_TEXT,
                              st->has_back_stack ? "BackStack: ON" : "BackStack: OFF");
    ui_update_status_(st);
    LOGI("UI_BACKSTACK enabled=%d rc=%d", st->has_back_stack ? 1 : 0, (int)rc);
    ui_log_geom_(st, "back_btn");
}

static void ui_on_combo_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    HelloState *st = (HelloState *)user;
    LnvValue v;
    LNV_UNUSED(ev);
    memset(&v, 0, sizeof(v));
    if (lnv_node_get(ui, st->combo, LNV_PROP_SELECTED_INDEX, &v) == LNV_OK && v.type == LNV_VALUE_INT32) {
        LOGI("UI_COMBO idx=%d", (int)v.u.i);
    }
    ui_log_geom_(st, "combo");
}

static void ui_on_tf_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    HelloState *st = (HelloState *)user;
    LnvValue v;
    LNV_UNUSED(ev);
    memset(&v, 0, sizeof(v));
    if (lnv_node_get(ui, st->tf, LNV_PROP_TEXT, &v) == LNV_OK && v.type == LNV_VALUE_STRING) {
        LOGI("UI_TF len=%zu text='%.*s'", v.u.str.len, (int)v.u.str.len,
             v.u.str.ptr != NULL ? v.u.str.ptr : "");
    }
    ui_log_geom_(st, "tf");
}

static void ui_on_ta_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    HelloState *st = (HelloState *)user;
    char buf[512];
    size_t total = 0u, got = 0u;
    LNV_UNUSED(ev);
    if (lnv_text_area_byte_length(ui, st->ta, &total) == LNV_OK) {
        LnvResult tr = lnv_text_area_get_text(ui, st->ta, 0u, buf, sizeof(buf), &got);
        if (tr == LNV_OK || tr == LNV_ERR_LIMIT_EXCEEDED) {
            buf[got < sizeof(buf) ? got : sizeof(buf) - 1u] = '\0';
            LOGI("UI_TA len=%zu text='%s'", total, buf);
        }
    }
    ui_log_geom_(st, "ta");
}

static void ui_load_android_fonts_(LnvApp *app, LnvUi *ui)
{
    LnvTextEngine *eng = lnv_app_text_engine(app);
    LnvFontSource srcs[2];
    uint32_t count = 0u;
    LnvFontCollectionDesc fcd;
    LnvFontCollection *col = NULL;
    static const char *k_candidates[] = {
        "/system/fonts/Roboto-Regular.ttf",
        "/system/fonts/NotoSansCJK-Regular.ttc",
    };
    size_t i;
    if (eng == NULL || ui == NULL) return;
    for (i = 0u; i < 2u; ++i) {
        if (access(k_candidates[i], R_OK) == 0) {
            memset(&srcs[count], 0, sizeof(srcs[count]));
            srcs[count].path = k_candidates[i];
            count++;
        }
    }
    if (count == 0u) {
        LOGI("UI_FONTS none readable");
        return;
    }
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = srcs;
    fcd.source_count = count;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (lnv_font_collection_create(eng, &fcd, &col) == LNV_OK) {
        LnvResult r = lnv_ui_set_fonts(ui, col);
        LOGI("UI_FONTS loaded=%u set_rc=%d", count, (int)r);
        lnv_font_collection_release(col);
    } else {
        LOGI("UI_FONTS create failed");
    }
}

static bool ui_build_demo_(HelloState *st)
{
    static const char *const k_combo_items[] = {"Alpha", "Beta", "Gamma", "Delta"};
    LnvUi *ui = st->ui;
    LnvNode root, dock, top_col, row, bot_col, sv_col, spacer, ta_lbl, tf_lbl;
    LnvValue pad;
    if (ui == NULL) return false;
    if (lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                            LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) != LNV_OK) {
        LOGI("UI_DEMO register_builtin_widgets failed");
        return false;
    }
    ui_load_android_fonts_(st->app, ui);
    root = lnv_ui_root(ui);
    if (lnv_node_create(ui, LNV_WIDGET_DOCK, &dock) != LNV_OK) return false;
    pad.type = LNV_VALUE_THICKNESS;
    pad.u.thickness = lnv_thickness(12.0f, 12.0f, 12.0f, 12.0f);
    (void)lnv_node_set(ui, dock, LNV_PROP_PADDING, &pad);
    (void)lnv_node_append(ui, root, dock);

    /* Top bar: status text + BackStack toggle button + ComboBox. */
    (void)lnv_node_create(ui, LNV_WIDGET_COLUMN, &top_col);
    (void)lnv_node_set_enum(ui, top_col, LNV_PROP_DOCK_SIDE, 1u); /* top */
    (void)lnv_node_set_float(ui, top_col, LNV_PROP_GAP, 8.0f);
    (void)lnv_node_append(ui, dock, top_col);

    (void)lnv_node_create(ui, LNV_WIDGET_TEXT, &st->status_lbl);
    (void)lnv_node_append(ui, top_col, st->status_lbl);
    ui_update_status_(st);

    (void)lnv_node_create(ui, LNV_WIDGET_ROW, &row);
    (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f);
    (void)lnv_node_append(ui, top_col, row);

    (void)lnv_node_create(ui, LNV_WIDGET_BUTTON, &st->back_btn);
    (void)lnv_node_set_string(ui, st->back_btn, LNV_PROP_TEXT, "BackStack: OFF");
    (void)lnv_node_set_length(ui, st->back_btn, LNV_PROP_HEIGHT, lnv_length_dp(42.0f));
    (void)lnv_node_on(ui, st->back_btn, LNV_UI_EVENT_CLICK, 0u, ui_on_back_btn_click_, st, NULL);
    (void)lnv_node_append(ui, row, st->back_btn);

    (void)lnv_node_create(ui, LNV_WIDGET_COMBO_BOX, &st->combo);
    (void)lnv_node_set_length(ui, st->combo, LNV_PROP_WIDTH, lnv_length_dp(150.0f));
    (void)lnv_node_set_length(ui, st->combo, LNV_PROP_HEIGHT, lnv_length_dp(42.0f));
    (void)lnv_combo_box_set_items(ui, st->combo, k_combo_items, 4u);
    (void)lnv_node_set_int(ui, st->combo, LNV_PROP_SELECTED_INDEX, 0);
    (void)lnv_node_on(ui, st->combo, LNV_UI_EVENT_VALUE_CHANGED, 0u, ui_on_combo_change_, st, NULL);
    (void)lnv_node_append(ui, row, st->combo);

    /* Bottom: TextField pinned to bottom edge to test soft-keyboard pan avoidance. */
    (void)lnv_node_create(ui, LNV_WIDGET_COLUMN, &bot_col);
    (void)lnv_node_set_enum(ui, bot_col, LNV_PROP_DOCK_SIDE, 3u); /* bottom */
    (void)lnv_node_set_float(ui, bot_col, LNV_PROP_GAP, 4.0f);
    (void)lnv_node_append(ui, dock, bot_col);

    (void)lnv_node_create(ui, LNV_WIDGET_TEXT, &tf_lbl);
    (void)lnv_node_set_string(ui, tf_lbl, LNV_PROP_TEXT, "Bottom TextField:");
    (void)lnv_node_append(ui, bot_col, tf_lbl);

    (void)lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &st->tf);
    (void)lnv_node_set_length(ui, st->tf, LNV_PROP_HEIGHT, lnv_length_dp(44.0f));
    (void)lnv_node_set_string(ui, st->tf, LNV_PROP_PLACEHOLDER, "Tap to type...");
    (void)lnv_node_on(ui, st->tf, LNV_UI_EVENT_VALUE_CHANGED, 0u, ui_on_tf_change_, st, NULL);
    (void)lnv_node_append(ui, bot_col, st->tf);

    /* Center (fill): ScrollView containing spacer + multi-line TextArea. */
    (void)lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &st->sv);
    (void)lnv_node_set_enum(ui, st->sv, LNV_PROP_DOCK_SIDE, 4u); /* fill */
    (void)lnv_node_append(ui, dock, st->sv);

    (void)lnv_node_create(ui, LNV_WIDGET_COLUMN, &sv_col);
    (void)lnv_node_set_float(ui, sv_col, LNV_PROP_GAP, 8.0f);
    (void)lnv_node_append(ui, st->sv, sv_col);

    (void)lnv_node_create(ui, LNV_WIDGET_PANEL, &spacer);
    (void)lnv_node_set_length(ui, spacer, LNV_PROP_HEIGHT,
                              lnv_length_dp(g_long_text ? 8.0f : 180.0f));
    (void)lnv_node_append(ui, sv_col, spacer);

    (void)lnv_node_create(ui, LNV_WIDGET_TEXT, &ta_lbl);
    (void)lnv_node_set_string(ui, ta_lbl, LNV_PROP_TEXT, "TextArea (inside ScrollView):");
    (void)lnv_node_append(ui, sv_col, ta_lbl);

    (void)lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &st->ta);
    (void)lnv_node_set_length(ui, st->ta, LNV_PROP_HEIGHT, lnv_length_dp(160.0f));
    if (g_long_text) {
        static char s_long[5201];
        size_t pos = 0u;
        while (pos + 20u <= 5200u) {
            memcpy(s_long + pos, "0123456789abcdefghj\n", 20u);
            pos += 20u;
        }
        s_long[pos] = '\0';
        {
            LnvTextRange sel = {2600u, 2600u};
            (void)lnv_text_area_set_text(ui, st->ta, s_long, pos);
            (void)lnv_text_area_set_selection(ui, st->ta, sel);
        }
        LOGI("UI_TA_INIT long_len=%zu", pos);
    }
    (void)lnv_node_on(ui, st->ta, LNV_UI_EVENT_VALUE_CHANGED, 0u, ui_on_ta_change_, st, NULL);
    (void)lnv_node_append(ui, sv_col, st->ta);
    ime_probe_controls(ui, sv_col, st->tf, st->ta);

    LOGI("UI_DEMO ready boot=%u", g_boot_count);
    return true;
}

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
    if (!st->ui_mode) ime_probe_event(ev);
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
        if (st->ui_mode) ui_log_geom_(st, "insets");
        return false;
    }
    case LNV_EVENT_BACK_REQUESTED: {
        bool consume = (st->ui_mode && st->has_back_stack && ev->u.back.phase == LNV_BACK_COMMIT);
        if (ev->u.back.phase == LNV_BACK_COMMIT) st->back_commit_count++;
        if (consume) st->back_consumed_count++;
        if (st->ui_mode) ui_update_status_(st);
        LOGI("UI_BACK phase=%u edge=%u progress=%.2f has_bs=%d consume=%d commits=%u consumed=%u",
             (unsigned)ev->u.back.phase, (unsigned)ev->u.back.edge, ev->u.back.progress,
             st->has_back_stack ? 1 : 0, consume ? 1 : 0,
             st->back_commit_count, st->back_consumed_count);
        return consume;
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
        st->text_editing_count++;
        LOGI("TEXT_EDITING count=%u cursor=%d sel_len=%d text='%s'",
             st->text_editing_count, ev->u.editing.cursor, ev->u.editing.selection_length,
             ev->u.editing.text != NULL ? ev->u.editing.text : "");
        return false;
    case LNV_EVENT_TEXT_INPUT:
        st->text_input_count++;
        LOGI("TEXT_INPUT count=%u text='%s'",
             st->text_input_count, ev->u.text.text != NULL ? ev->u.text.text : "");
        return false;
    case LNV_EVENT_POINTER_DOWN: {
        LnvPlatformWindow *pw = (st->main_win != NULL) ? lnv_window_platform(st->main_win) : NULL;
        st->pointer_down = true;
        st->ptr_x = ev->u.pointer.x;
        st->ptr_y = ev->u.pointer.y;
        st->touch_count++;
        LOGI("TOUCH type=down ptr=%llu x=%.1f y=%.1f total=%u",
             (unsigned long long)ev->u.pointer.pointer_id, st->ptr_x, st->ptr_y, st->touch_count);
        if (st->ui_mode) {
            ui_log_geom_(st, "touch_down");
            return false;
        }
        /* Top button strip (y in [240, 310] DIP): IME | HAPTIC | ORIENTATION. */
        if (pw != NULL && st->ptr_y >= 240.0f && st->ptr_y <= 310.0f) {
            if (st->ptr_x >= 24.0f && st->ptr_x < 144.0f) {
                LnvTextInputConfig cfg = lnv_text_input_config_default();
                st->ime_open = !st->ime_open;
                cfg.enabled = st->ime_open;
                cfg.kind = g_search_ime ? LNV_TEXT_INPUT_SEARCH : LNV_TEXT_INPUT_DEFAULT;
                cfg.action = g_search_ime ? LNV_TEXT_ACTION_SEARCH : LNV_TEXT_ACTION_DONE;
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
    if (!st->ui_mode) ime_probe_frame(st->main_win);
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

typedef struct HelloSort {
    const LnvCollator *collator;
    const LnvStr *items;
    uint32_t count;
    uint32_t *order;
    LnvResult result;
    int64_t ns;
} HelloSort;

static void hello_sort(void *user)
{
    HelloSort *s = (HelloSort *)user;
    const int64_t begin = lnv_time_now_ns();
    s->result = lnv_collator_sort(s->collator, s->items, s->count, s->order, NULL);
    s->ns = lnv_time_now_ns() - begin;
}

/* The order of a few names in some languages, and how long many names take, here and on a thread that Java does not know. */
static void hello_log_collation(LnvPlatform *p)
{
    static const char *const languages[] = {"zh-CN", "zh-TW", "de-DE", "sv-SE", NULL};
    const LnvStr names[] = {
        LNV_STR("\xE5\xBC\xA0\xE4\xB8\x89"), LNV_STR("\xE6\x9D\x8E\xE5\x9B\x9B"), LNV_STR("\xE9\x87\x8D\xE5\xBA\x86"), LNV_STR("\xE9\x98\xBF\xE6\x98\x8E"),
        LNV_STR("Zoe"), LNV_STR("\xC3\x84rger"), LNV_STR("bob"), LNV_STR("Alice"), LNV_STR("Teil 10"), LNV_STR("Teil 2"),
    };
    enum { NAMES = 10, MANY = 100000, NAME_BYTES = 24 };
    LnvCollatorDesc d = lnv_collator_desc_default();
    char *text = (char *)malloc((size_t)MANY * NAME_BYTES);
    LnvStr *items = (LnvStr *)malloc((size_t)MANY * sizeof(LnvStr));
    uint32_t *order = (uint32_t *)malloc((size_t)MANY * 2u * sizeof(uint32_t)), few[NAMES], i, k, wrong = 0u, bad;
    d.platform = p;
    for (i = 0u; i < sizeof(languages) / sizeof(languages[0]); ++i) {
        LnvCollator *c = NULL;
        LnvResult r;
        char line[256];
        size_t n = 0u;
        d.language = languages[i];
        r = lnv_collator_create(&d, &c);
        if (r == LNV_OK) r = lnv_collator_sort(c, names, NAMES, few, NULL);
        bad = 0u;
        for (k = 0u; r == LNV_OK && k < NAMES; ++k) {
            const LnvStr s = names[few[k]];
            if (k > 0u && lnv_collator_compare(c, names[few[k - 1u]], s) >= 0) ++bad;
            if (n + s.len + 3u > sizeof(line)) break;
            memcpy(line + n, s.ptr, s.len);
            memcpy(line + n + s.len, ", ", 2u);
            n += s.len + 2u;
        }
        line[n] = '\0';
        LOGI("COLLATE %s rc=%d disagree=%u: %s", languages[i] != NULL ? languages[i] : "(user)", (int)r, (unsigned)bad, line);
        if (i == 0u && r == LNV_OK && text != NULL && items != NULL && order != NULL) {
            HelloSort here, there;
            LnvThread *thread = NULL;
            for (k = 0u; k < MANY; ++k) {
                char *const at = text + (size_t)k * NAME_BYTES;
                const uint32_t x = k * 2654435761u;
                const int len = snprintf(at, NAME_BYTES, "%s%s%u", names[x >> 30].ptr, names[(x >> 28) & 3u].ptr, (unsigned)(x >> 8) % 1000u);
                items[k] = lnv_str_make(at, len > 0 && len < NAME_BYTES ? (size_t)len : 0u);
            }
            memset(&here, 0, sizeof(here));
            here.collator = c;
            here.items = items;
            here.count = MANY;
            here.order = order;
            there = here;
            there.order = order + MANY;
            hello_sort(&here);
            r = lnv_thread_create(NULL, hello_sort, &there, "collate", &thread);
            if (r == LNV_OK) lnv_thread_join(thread);
            for (k = 0u; k < MANY; ++k) {
                if (order[k] != order[MANY + k]) ++wrong;
            }
            LOGI("COLLATE %u names: rc=%d %lld ms; other thread rc=%d %lld ms, %u places differ", (unsigned)MANY, (int)here.result, (long long)(here.ns / LNV_NS_PER_MS),
                 r != LNV_OK ? (int)r : (int)there.result, (long long)(there.ns / LNV_NS_PER_MS), (unsigned)wrong);
        }
        lnv_collator_destroy(c);
    }
    free(order);
    free(items);
    free(text);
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
    g_boot_count++;
    st.ui_mode = (g_ui_mode != 0);
    st.focused = true;
    st.backend_name = "unknown";

    log_sink.write = hello_log_write;
    log_sink.min_level = st.ui_mode ? LNV_LOG_DEBUG : LNV_LOG_INFO;
    cd.log = &log_sink;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) {
        LOGI("FATAL lnv_context_create failed");
        return;
    }

    ad = lnv_app_desc_default();
    gd = lnv_gpu_device_desc_default();
    gd.backend = LNV_GPU_BACKEND_AUTO;
    ad.app_name = st.ui_mode ? "Lunivect Android UI Demo" : "Lunivect Android Hello";
    ad.gpu = &gd;
    ad.callbacks.event = hello_on_event;
    ad.callbacks.frame = st.ui_mode ? NULL : hello_on_frame;
    ad.callbacks.user = &st;
    if (lnv_app_create(ctx, &ad, &app) != LNV_OK) {
        LOGI("FATAL lnv_app_create failed: %s", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }
    st.app = app;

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
    LOGI("BOOT mode=%s boot=%u backend=%s adapter=%s api=%d data_dir_ok=%d data_len=%zu",
         st.ui_mode ? "ui" : "smoke", g_boot_count,
         st.backend_name, caps.device_name, android_get_device_api_level(),
         dir_rc == LNV_OK ? 1 : 0, data_len);
    {
        LnvPlatform *p = lnv_app_platform(app);
        LnvStrBuf locs;
        uint32_t loc_n = 0u;
        LnvFolder folder;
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
        for (folder = LNV_FOLDER_CONFIG; folder <= LNV_FOLDER_PROGRAM; ++folder) {
            const LnvResult fr = lnv_folder_path(p, folder, "org.lunivect.hello", &locs);
            LOGI("FOLDER %u rc=%d path='%s'", (unsigned)folder, (int)fr, lnv_strbuf_cstr(&locs));
        }
        lnv_strbuf_destroy(&locs);
        hello_log_collation(p);
        spr = lnv_platform_system_prefs(p, &sp);
        LOGI("SYSTEM_PREFS rc=%d theme=%d sys_theme=%d known=0x%x hc=%d rm=%d",
             (int)spr, (int)sp.theme, (int)lnv_platform_system_theme(p),
             (unsigned)sp.known_mask, sp.high_contrast ? 1 : 0, sp.reduced_motion ? 1 : 0);
    }

    if (!st.ui_mode) {
        if (lnv_render2d_create(st.device, NULL, &st.r2d) != LNV_OK) {
            LOGI("FATAL lnv_render2d_create failed: %s", lnv_context_last_error(ctx));
            lnv_app_destroy(app);
            lnv_context_destroy(ctx);
            return;
        }
    }

    wd = lnv_window_desc_default();
    wd.title = st.ui_mode ? "Lunivect Android UI Demo" : "Lunivect Android Hello";
    wd.width = 400;
    wd.height = 800;
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP; /* desktop hints ignored on mobile */
    wd.frame_mode = st.ui_mode ? LNV_FRAME_ON_DEMAND : LNV_FRAME_CONTINUOUS;
    wd.ui = st.ui_mode;
    if (lnv_window_create(app, &wd, &st.main_win) != LNV_OK) {
        LOGI("FATAL lnv_window_create failed: %s", lnv_context_last_error(ctx));
        if (st.r2d != NULL) lnv_render2d_destroy(st.r2d);
        lnv_app_destroy(app);
        lnv_context_destroy(ctx);
        return;
    }

    if (st.ui_mode) {
        st.ui = lnv_window_ui(st.main_win);
        if (!ui_build_demo_(&st)) {
            LOGI("FATAL ui_build_demo_ failed");
            lnv_app_destroy(app);
            lnv_context_destroy(ctx);
            return;
        }
    } else {
        /* RFC-0025 §4.1: verify second native window returns LNV_ERR_UNSUPPORTED. */
        second_rc = lnv_window_create(app, &wd, &win2);
        LOGI("SECOND_WINDOW_RC=%d (expected %d UNSUPPORTED)", (int)second_rc, (int)LNV_ERR_UNSUPPORTED);
    }

    run_rc = lnv_app_run(app);
    LOGI("RUN_EXIT rc=%d frames=%llu last_err=%s",
         (int)run_rc, (unsigned long long)st.frame_count, lnv_context_last_error(ctx));

    if (st.r2d != NULL) lnv_render2d_destroy(st.r2d);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
}
