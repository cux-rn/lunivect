/*
 * Lunivect App - tests: a tab of a DockSpace is dragged out of a window, and back from the new one (RFC-0023 §2.7)
 * SPDX-License-Identifier: MIT
 *
 * No window is opened: the platform is the one for hosts, which gets places for its windows here, and the graphics device the one for tests.
 */
#include "lnv_test.h"
#include "app_internal.h"
#include "../platform/platform_internal.h"
#include "../gpu/test_backend.h"
#include "lunivect/core/time.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define DW_WINDOWS 8u

static struct {
    TestBackend gpu;
    const LnvPlatformBackendIface *real;
    LnvPlatformBackendIface iface;
    float scale;
    struct {
        const LnvPlatformWindow *w;
        int32_t x, y;
    } at[DW_WINDOWS];                   /* where a window is on the desktop */
} dw_;

static uint32_t dw_slot_(const LnvPlatformWindow *w)
{
    uint32_t i;
    for (i = 0u; i < DW_WINDOWS && dw_.at[i].w != w; ++i) {}
    return i;
}

static LnvResult dw_create_window_(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc)
{
    LnvPlatformWindowDesc d = *desc;
    const uint32_t i = dw_slot_(NULL);
    LNV_CHECK(i < DW_WINDOWS);
    if (i == DW_WINDOWS) return LNV_ERR_LIMIT_EXCEEDED;
    dw_.at[i].w = w;
    d.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    d.host_surface.window = w;
    d.host_scale = dw_.scale;
    d.parent = NULL;
    d.flags &= LNV_PLATFORM_WINDOW_RESIZABLE;
    return dw_.real->window_create(p, w, &d);
}

static void dw_destroy_window_(LnvPlatform *p, LnvPlatformWindow *w)
{
    const uint32_t i = dw_slot_(w);
    if (i < DW_WINDOWS) dw_.at[i].w = NULL;
    if (dw_.real->window_destroy != NULL) dw_.real->window_destroy(p, w);
}

static LnvResult dw_show_(LnvPlatform *p, LnvPlatformWindow *w, bool show)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    LNV_UNUSED(show);
    return LNV_OK;
}

static LnvResult dw_get_position_(const LnvPlatform *p, const LnvPlatformWindow *w, int32_t *out_x, int32_t *out_y)
{
    const uint32_t i = dw_slot_(w);
    LNV_UNUSED(p);
    if (i == DW_WINDOWS) return LNV_ERR_NOT_FOUND;
    *out_x = dw_.at[i].x;
    *out_y = dw_.at[i].y;
    return LNV_OK;
}

static LnvResult dw_set_position_(LnvPlatform *p, LnvPlatformWindow *w, int32_t x, int32_t y)
{
    const uint32_t i = dw_slot_(w);
    LNV_UNUSED(p);
    if (i == DW_WINDOWS) return LNV_ERR_NOT_FOUND;
    dw_.at[i].x = x;
    dw_.at[i].y = y;
    return LNV_OK;
}

static void dw_caps_(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    dw_.real->caps_ex(p, out);
    out->window_position = true;
}

static LnvResult dw_create_platform_(LnvContext *ctx, const LnvPlatformDesc *desc, LnvPlatform **out)
{
    LnvPlatformDesc d = *desc;
    LnvResult r;
    d.backend = LNV_PLATFORM_BACKEND_HOST;
    r = lnv_platform_create(ctx, &d, out);
    if (r != LNV_OK) return r;
    dw_.real = (*out)->be;
    dw_.iface = *dw_.real;
    dw_.iface.window_create = dw_create_window_;
    dw_.iface.window_destroy = dw_destroy_window_;
    dw_.iface.window_show = dw_show_;
    dw_.iface.window_get_position = dw_get_position_;
    dw_.iface.window_set_position = dw_set_position_;
    dw_.iface.caps_ex = dw_caps_;
    (*out)->be = &dw_.iface;
    return LNV_OK;
}

static LnvResult dw_create_device_(LnvContext *ctx, const LnvGpuDeviceDesc *desc, LnvGpuDevice **out)
{
    LNV_UNUSED(desc);
    return lnv_gpu_device_create_custom(ctx, NULL, &dw_.gpu.iface, &dw_.gpu, out);
}

static void dw_poll_(LnvApp *app)
{
    LNV_CHECK_OK(lnv_app_poll(app, NULL));
    LNV_CHECK_OK(lnv_app_poll(app, NULL));
}

static void dw_pointer_(LnvApp *app, const LnvPlatformWindow *w, LnvEventType type, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.window_id = lnv_platform_window_id(w);
    ev.timestamp_ns = lnv_time_now_ns();
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = type == LNV_EVENT_POINTER_UP ? 0u : LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(app), &ev));
    dw_poll_(app);
}

/* The window of the platform that is not `main`. */
static LnvPlatformWindow *dw_floating_(LnvApp *app, const LnvPlatformWindow *main, uint32_t *out_count)
{
    LnvPlatformWindow *w, *one = NULL;
    *out_count = 0u;
    for (w = lnv_app_platform(app)->windows; w != NULL; w = w->next) {
        if (w == main) continue;
        one = w;
        *out_count += 1u;
    }
    return one;
}

static void dw_on_layout_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    *(uint32_t *)user += 1u;
}

/* The window is at (x, y) on the desktop, in its units: on Windows and Linux there are `scale` of them in a DIP, on macOS one. */
static void dw_out_and_back_(float scale, bool drag_drop)
{
    static const char *const ids[3] = {"a", "b", "c"};
    LnvAppPresentHooksForTest_ hooks;
    LnvTrackingAllocator tracker;
    LnvAllocStats stats;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvWindow *w = NULL;
    LnvPlatformWindow *pw, *out;
    LnvUi *ui;
    LnvNode dock = {0u};
    uint32_t i, count, layouts = 0u, slot;
    bool floating = false;
#if defined(__APPLE__)
    const float units = 1.0f;
#else
    const float units = scale;
#endif
    memset(&dw_, 0, sizeof(dw_));
    memset(&hooks, 0, sizeof(hooks));
    dw_.scale = scale;
    hooks.create_platform = dw_create_platform_;
    hooks.create_device = dw_create_device_;
    tb_init(&dw_.gpu, false);
#if defined(__APPLE__)
    dw_.gpu.caps.shader_format = LNV_GPU_SHADER_MSL;
#endif
    lnv_app_set_present_hooks_for_test_(&hooks);
    LNV_CHECK_OK(lnv_tracking_allocator_init(&tracker, NULL));
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_app_create(ctx, &ad, &app) == LNV_OK);
    if (drag_drop) LNV_CHECK_OK(lnv_app_enable_drag_drop(app, 0u));
    wd.title = "main";
    wd.width = 800;
    wd.height = 600;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(app, &wd, &w) == LNV_OK);
    pw = lnv_window_platform(w);
    slot = dw_slot_(pw);
    LNV_REQUIRE(slot < DW_WINDOWS);
    dw_.at[slot].x = 100;
    dw_.at[slot].y = 50;
    ui = lnv_window_ui(w);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), dock));
    LNV_CHECK_OK(lnv_node_on(ui, dock, LNV_UI_EVENT_LAYOUT_CHANGE, 0u, dw_on_layout_, &layouts, NULL));
    for (i = 0u; i < 3u; ++i) {
        LnvDockPanelDesc pd = lnv_dock_panel_desc_default();
        pd.panel_id = ids[i];
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &pd.content));
        LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, i == 0u ? NULL : "a", i == 2u ? LNV_DOCK_DROP_RIGHT : LNV_DOCK_DROP_CENTER, 0.5f));
    }
    dw_poll_(app);

    for (i = 0u; i < 2u; ++i) { /* the window has been moved before the second time */
        const float to = 900.0f + 100.0f * (float)i;
        float x, y;
        layouts = 0u;
        dw_pointer_(app, pw, LNV_EVENT_POINTER_DOWN, 15.0f, 12.0f);      /* the tab of "a" the first time, and then there is "b" */
        dw_pointer_(app, pw, LNV_EVENT_POINTER_MOVE, 30.0f, 12.0f);
        dw_pointer_(app, pw, LNV_EVENT_POINTER_MOVE, to, 300.0f);
        LNV_CHECK(dw_floating_(app, pw, &count) == NULL && layouts == 0u);
        dw_pointer_(app, pw, LNV_EVENT_POINTER_UP, to, 300.0f);
        LNV_CHECK_OK(lnv_dock_space_is_floating(ui, dock, ids[i], &floating));
        out = dw_floating_(app, pw, &count);
        LNV_CHECK(floating && count == 1u && layouts == 1u);
        if (out == NULL) break;
        LNV_CHECK_OK(lnv_platform_window_get_position(out, &dw_.at[DW_WINDOWS - 1u].x, &dw_.at[DW_WINDOWS - 1u].y));
        x = (float)dw_.at[DW_WINDOWS - 1u].x;
        y = (float)dw_.at[DW_WINDOWS - 1u].y;
        printf("  %.1f units: main at %d %d, let go at %.0f 300, the new window at %.0f %.0f\n", (double)units, (int)dw_.at[slot].x, (int)dw_.at[slot].y,
               (double)to, (double)x, (double)y);
        /* The pointer is on its tab, as far from the left edge as it was in the old one, which was not wider. */
        LNV_CHECK(fabsf(((float)dw_.at[slot].x + to * units - x) / units - 15.0f) < 3.0f);
        LNV_CHECK(fabsf(((float)dw_.at[slot].y + 300.0f * units - y) / units - 12.0f) < 1.5f);

        /* And back, into the group of "c": from the other window, with its coordinates. */
        layouts = 0u;
        dw_pointer_(app, out, LNV_EVENT_POINTER_DOWN, 15.0f, 12.0f);
        dw_pointer_(app, out, LNV_EVENT_POINTER_MOVE, 30.0f, 12.0f);
        x = ((float)dw_.at[slot].x + 600.0f * units - x) / units;
        y = ((float)dw_.at[slot].y + 314.0f * units - y) / units;
        dw_pointer_(app, out, LNV_EVENT_POINTER_MOVE, x, y);
        dw_pointer_(app, out, LNV_EVENT_POINTER_UP, x, y);
        dw_poll_(app);
        LNV_CHECK_OK(lnv_dock_space_is_floating(ui, dock, ids[i], &floating));
        LNV_CHECK(!floating && layouts == 1u && dw_floating_(app, pw, &count) == NULL);

        {
            LnvEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_WINDOW_MOVED;
            ev.window_id = lnv_window_id(w);
            dw_.at[slot].x = -700;
            dw_.at[slot].y = 210;
            LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(app), &ev));
            dw_poll_(app);
        }
    }
    lnv_window_destroy(w);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &stats);
    LNV_CHECK_EQ_U64(stats.live_count, 0u);
    lnv_tracking_allocator_destroy(&tracker);
    tb_free(&dw_.gpu);
    lnv_app_set_present_hooks_for_test_(NULL);
}

static void test_dock_out_and_back(void)
{
    dw_out_and_back_(1.0f, false);
    dw_out_and_back_(1.5f, false);
    dw_out_and_back_(2.0f, true);
}

LNV_TEST_SUITE(app_dock_windows) = {
    {"app.dock.out_and_back", test_dock_out_and_back},
};
LNV_TEST_SUITE_COUNT(app_dock_windows);
