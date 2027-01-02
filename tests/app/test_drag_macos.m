/*
 * Lunivect App - tests: controls that are dragged from one window of a program to another one, and out of all of them, with the mouse of a Mac
 * (RFC-0040 section 6.2); and the tab of a DockSpace, which becomes a window where it is let go and goes back from there (RFC-0023 section 2.7).
 * SPDX-License-Identifier: MIT
 *
 * They move the mouse, so they only run with LNV_TEST_MOUSE=1: on a machine without a person.
 */
#include "lnv_test.h"
#include "app_internal.h"
#include "../platform/platform_internal.h"
#include "lunivect/core/time.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../platform/mac_screen.h"

/* Two windows, 200 x 150. In the first a DockSpace with one panel, which a card (60 x 40) fills that can be dragged, and right of it a box that
 * takes cards; in the second a box only. */
typedef struct AmFx {
    LnvContext *ctx;
    LnvApp *app;
    LnvWindow *w[2];
    LnvUi *ui[2];
    LnvNode card, dock, box[2];
    char log[512];
    LnvVec2 let_go;
    uint32_t overs, frames, layouts;
} AmFx;

static void am_note(AmFx *f, const char *what)
{
    (void)lnv_test_addf(f->log, sizeof(f->log), strlen(f->log), "%s%s", f->log[0] != '\0' ? " " : "", what);
}

static const char *am_action(LnvDragAction a)
{
    return a == LNV_DRAG_ACTION_COPY ? "copy" : a == LNV_DRAG_ACTION_MOVE ? "move" : a == LNV_DRAG_ACTION_LINK ? "link" : "none";
}

static void am_on_prepare(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvUiDragDesc d = lnv_ui_drag_desc_default();
    d.local_type = "app/card";
    d.local = user;
    d.allowed = LNV_DRAG_ACTION_MOVE;
    if (lnv_ui_start_drag(ui, ev->current, &d) == LNV_OK) am_note((AmFx *)user, "start");
}

static void am_on_over(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_CHECK(((const LnvDragOverEventArgs *)ev->args)->local == user);
    ((AmFx *)user)->overs += 1u;
}

static void am_on_drop(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    AmFx *f = (AmFx *)user;
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
    char text[96];
    (void)snprintf(text, sizeof(text), "drop%d(%s %s)", ui == f->ui[1] ? 1 : 0, a->type, am_action(a->action));
    am_note(f, text);
}

static void am_on_finish(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    AmFx *f = (AmFx *)user;
    const LnvDragFinishEventArgs *a = (const LnvDragFinishEventArgs *)ev->args;
    char text[96];
    f->let_go = a->position;
    (void)snprintf(text, sizeof(text), "finish(%s%s%s)", am_action(a->action), a->cancelled ? " cancelled" : "", a->outside ? " outside" : "");
    am_note(f, text);
    LNV_UNUSED(ui);
}

static void am_on_layout(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((AmFx *)user)->layouts += 1u;
}

static uint32_t am_frames(const AmFx *f)
{
    LnvAppCounters c;
    lnv_app_counters(f->app, &c);
    return (uint32_t)c.frames;
}

static void am_run(AmFx *f, int ms)
{
    const int64_t end = lnv_time_now_ns() + (int64_t)ms * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end) {
        @autoreleasepool {
            LNV_CHECK_OK(lnv_app_poll(f->app, NULL));
        }
        lnv_sleep_ns(3 * LNV_NS_PER_MS);
    }
}

static void am_hand(AmFx *f, double x0, double y0, double x1, double y1)
{
    MacPath path = {0};
    pthread_t hand;
    uint32_t before;
    path.x0 = x0;
    path.y0 = y0;
    path.x1 = x1;
    path.y1 = y1;
    path.hold_ms = 200;
    f->log[0] = '\0';
    f->overs = f->layouts = 0u;
    before = am_frames(f);
    f->let_go.x = f->let_go.y = -1.0f;
    LNV_CHECK(pthread_create(&hand, NULL, mac_hand, &path) == 0);
    am_run(f, 1500);
    (void)pthread_join(hand, NULL);
    f->frames = am_frames(f) - before;
    am_run(f, 900);
}

static void am_drag(AmFx *f, double x0, double y0, double x1, double y1)
{
    am_hand(f, x0, y0, x1, y1);
    if (strstr(f->log, "finish") == NULL) {
        mac_say_who("the drag has not ended; from", x0, y0);
        mac_say_who("to", x1, y1);
    }
}

static LnvNode am_panel(AmFx *f, LnvUi *ui, LnvColor8 color, bool box)
{
    LnvNode n = {0u};
    LnvValue fill;
    memset(&fill, 0, sizeof(fill));
    fill.type = LNV_VALUE_BRUSH;
    fill.u.brush.kind = LNV_PAINT_SOLID;
    fill.u.brush.color = color;
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &n));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(box ? 60.0f : 100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(box ? 150.0f : 90.0f)));
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &fill));
    if (box) {
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_DROP_TYPES, "app/card"));
        LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_DRAG_OVER, 0u, am_on_over, f, NULL));
        LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_DROP, 0u, am_on_drop, f, NULL));
    } else {
        LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_DRAG_PREPARE, 0u, am_on_prepare, f, NULL));
        LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_DRAG_FINISH, 0u, am_on_finish, f, NULL));
    }
    return n;
}

static NSWindow *am_ns(LnvPlatformWindow *w)
{
    LnvNativeSurface s;
    if (w == NULL || lnv_platform_window_native_surface(w, &s) != LNV_OK) return nil;
    return ((NSView *)s.window).window;
}

/* The system keeps the click for itself that brings a window to the front. So the first window is there before anything is dragged from it. */
static void am_click(AmFx *f, double x, double y)
{
    NSWindow *const ns = am_ns(lnv_window_platform(f->w[0]));
    int i;
    for (i = 0; i < 5; ++i) {
        mac_mouse(kCGEventMouseMoved, x, y);
        mac_mouse(kCGEventLeftMouseDown, x, y);
        mac_mouse(kCGEventLeftMouseUp, x, y);
        am_run(f, 400);
        if (NSApp.active && ns.keyWindow) return;
        printf("  the first window is not at the front after click %d\n", i + 1);
    }
    LNV_CHECK(NSApp.active && ns.keyWindow);
}

static bool am_open(AmFx *f)
{
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvDockPanelDesc pd = lnv_dock_panel_desc_default();
    const char *mouse = getenv("LNV_TEST_MOUSE");
    int i;
    memset(f, 0, sizeof(*f));
    if (mouse == NULL || mouse[0] != '1') {
        printf("  not run: it moves the mouse (LNV_TEST_MOUSE=1)\n");
        return false;
    }
    LNV_CHECK_OK(lnv_context_create(NULL, &f->ctx));
    gd.flags = LNV_GPU_DEVICE_DEBUG;
    ad.app_name = "Lunivect drags";
    ad.gpu = &gd;
    if (lnv_app_create(f->ctx, &ad, &f->app) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "%s", lnv_context_last_error(f->ctx));
        lnv_context_destroy(f->ctx);
        return false;
    }
    LNV_CHECK_OK(lnv_app_enable_drag_drop(f->app, 0u));
    for (i = 0; i < 2; ++i) {
        LnvWindowDesc d = lnv_window_desc_default();
        LnvNode row = {0u};
        d.title = i == 0 ? "one" : "two";
        d.width = 200;
        d.height = 150;
        d.flags = LNV_PLATFORM_WINDOW_BORDERLESS;
        d.frame_mode = LNV_FRAME_CONTINUOUS;
        d.ui = true;
        LNV_CHECK_OK(lnv_window_create(f->app, &d, &f->w[i]));
        if (f->w[i] == NULL) return true;
        f->ui[i] = lnv_window_ui(f->w[i]);
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui[i], LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO));
        LNV_CHECK_OK(lnv_node_create(f->ui[i], LNV_WIDGET_ROW, &row));
        LNV_CHECK_OK(lnv_node_append(f->ui[i], lnv_ui_root(f->ui[i]), row));
        if (i == 0) {
            f->card = am_panel(f, f->ui[0], lnv_color8(200u, 100u, 50u, 255u), false);
            LNV_CHECK_OK(lnv_node_create(f->ui[0], LNV_WIDGET_DOCK_SPACE, &f->dock));
            LNV_CHECK_OK(lnv_node_set_length(f->ui[0], f->dock, LNV_PROP_WIDTH, lnv_length_dp(130.0f)));
            LNV_CHECK_OK(lnv_node_set_length(f->ui[0], f->dock, LNV_PROP_HEIGHT, lnv_length_dp(150.0f)));
            LNV_CHECK_OK(lnv_node_append(f->ui[0], row, f->dock));
            LNV_CHECK_OK(lnv_node_on(f->ui[0], f->dock, LNV_UI_EVENT_LAYOUT_CHANGE, 0u, am_on_layout, f, NULL));
            pd.panel_id = "cards";
            pd.content = f->card;
            LNV_CHECK_OK(lnv_dock_space_add_panel(f->ui[0], f->dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        }
        f->box[i] = am_panel(f, f->ui[i], lnv_color8(0u, 0u, 255u, 255u), true);
        LNV_CHECK_OK(lnv_node_append(f->ui[i], row, f->box[i]));
        [am_ns(lnv_window_platform(f->w[i])) setFrameOrigin:NSMakePoint(200 + 260 * i, 420)];
        [am_ns(lnv_window_platform(f->w[i])) orderFrontRegardless];
    }
    am_run(f, 500);
    return true;
}

static void test_macos_drag(void)
{
    AmFx f;
    bool floating = false;
    LnvPlatformWindow *w;
    NSWindow *out = nil;
    MacPixel px;
    CGImageRef img;
    if (!am_open(&f)) return;
    if (f.w[1] != NULL) {
        /* The card lies at 200..330 x 420..540 on the screen, below the tab. */
        am_click(&f, 370, 440);

        am_drag(&f, 240, 480, 490, 480);                      /* into the other window, which has a UI of its own */
        printf("  to the other window: %s; over %u, %u frames\n", f.log, f.overs, f.frames);
        LNV_CHECK(strcmp(f.log, "start drop1(app/card move) finish(move)") == 0);
        LNV_CHECK(f.overs > 0u && f.frames > 20u);

        am_drag(&f, 240, 480, 300, 250);                      /* to where no window is */
        printf("  outside: %s at %.0f %.0f, %u frames\n", f.log, (double)f.let_go.x, (double)f.let_go.y, f.frames);
        LNV_CHECK(strcmp(f.log, "start finish(none outside)") == 0);
        LNV_CHECK(f.let_go.x > 98.0f && f.let_go.x < 102.0f && f.let_go.y > 318.0f && f.let_go.y < 322.0f);      /* 300 - 200, and 570 - 250 */

        /* The tab, which is 130 wide and as high as 542..570: a window, with the pointer at the same place of the tab. */
        am_hand(&f, 230, 558, 300, 250);
        LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui[0], f.dock, "cards", &floating));
        printf("  the tab outside: %s, onLayoutChange %u times; \"%s\"\n", floating ? "floats" : "does not float", f.layouts, f.log);
        LNV_CHECK(floating && f.layouts == 1u && f.log[0] == '\0');
        for (w = lnv_app_platform(f.app)->windows; w != NULL; w = w->next) {
            if (w != lnv_window_platform(f.w[0]) && w != lnv_window_platform(f.w[1])) out = am_ns(w);
        }
        LNV_CHECK(out != nil);
        if (out != nil) {
            const NSRect c = [out convertRectToScreen:out.contentView.frame];
            printf("  the new window: %.0f %.0f, %.0f x %.0f\n", c.origin.x, c.origin.y, c.size.width, c.size.height);
            LNV_CHECK(fabs(c.origin.x - 270) < 2 && fabs(NSMaxY(c) - 262) < 2 && c.size.width == 130 && c.size.height == 150);
            if (mac_may_look()) {
                img = mac_look(c);
                px = mac_pixel(img, 0.3, 0.5);
                printf("  it shows %d %d %d\n", px.r, px.g, px.b);
                LNV_CHECK(px.r > 180 && px.g > 80 && px.g < 120 && px.b < 80);
                CGImageRelease(img);
            }
            am_hand(&f, c.origin.x + 30, NSMaxY(c) - 12, 265, 480);      /* and back: nothing else is in the first window */
            LNV_CHECK_OK(lnv_dock_space_is_floating(f.ui[0], f.dock, "cards", &floating));
            printf("  the tab back: %s, onLayoutChange %u times\n", floating ? "floats" : "does not float", f.layouts);
            LNV_CHECK(!floating && f.layouts == 1u);
        }

        /* The window that the card comes from is quit in the middle of it: nothing waits for the mouse. */
        am_click(&f, 370, 440);
        {
            MacPath path = {0};
            pthread_t hand;
            path.x0 = 240;
            path.y0 = 480;
            path.x1 = 300;
            path.y1 = 250;
            path.hold_ms = 1500;
            f.log[0] = '\0';
            LNV_CHECK(pthread_create(&hand, NULL, mac_hand, &path) == 0);
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1200 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ lnv_app_quit(f.app); });
            {
                const int64_t t = lnv_time_now_ns();
                int64_t took;
                while (strstr(f.log, "finish") == NULL && lnv_time_now_ns() - t < 5 * LNV_NS_PER_SEC) {
                    @autoreleasepool {
                        (void)lnv_app_poll(f.app, NULL);
                    }
                    lnv_sleep_ns(3 * LNV_NS_PER_MS);
                }
                took = (lnv_time_now_ns() - t) / LNV_NS_PER_MS;
                printf("  quit: %s after %lld ms\n", f.log, (long long)took);
                LNV_CHECK(strstr(f.log, "finish(none cancelled") != NULL && took < 1950);      /* the button comes up after 2010 */
            }
            (void)pthread_join(hand, NULL);
        }
    }
    lnv_window_destroy(f.w[0]);
    lnv_window_destroy(f.w[1]);
    lnv_app_destroy(f.app);
    lnv_context_destroy(f.ctx);
}

LNV_TEST_SUITE(app_drag_macos) = {
    {"conformance.app.macos_drag", test_macos_drag},
};
LNV_TEST_SUITE_COUNT(app_drag_macos);
