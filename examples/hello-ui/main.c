/*
 * Lunivect example: hello-ui (T2-APP-02, RFC-0011 §15.1–§15.2).
 * SPDX-License-Identifier: MIT
 *
 * Pure UI standalone window hosted by Lunivect::App (callbacks.frame = NULL, LnvWindowDesc::ui = true):
 *   - Built-in Light/Dark theme following the system preference;
 *   - Layout containers (Column + Row) with an interactive custom card/button widget drawn via Render2D;
 *   - LnvStore data binding updating opacity/color on click;
 *   - On-demand scheduling (sleeps with 0 wakeups when idle).
 *
 * Options: --frames N (exit after N frames), --software (software GPU device).
 */
#include "lunivect/app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct DemoButtonState {
    uint32_t clicks;
} DemoButtonState;

static void demo_btn_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvStates st = lnv_node_states(self->ui, self->node);
    LnvColor8 fill = lnv_color8(44u, 118u, 224u, 255u);
    LnvPaint paint;
    LnvCornerRadii rad = lnv_corner_radii(8.0f);
    if ((st & LNV_STATE_PRESSED) != 0u) {
        fill = lnv_color8(28u, 86u, 178u, 255u);
    } else if ((st & LNV_STATE_HOVER) != 0u) {
        fill = lnv_color8(62u, 134u, 240u, 255u);
    }
    paint = lnv_paint_solid(fill);
    lnv_canvas_fill_rounded_rect(canvas, bounds, rad, &paint);
    if ((st & LNV_STATE_FOCUS_VISIBLE) != 0u) {
        LnvPaint ring = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 220u));
        LnvStroke ss;
        memset(&ss, 0, sizeof(ss));
        ss.width = 2.0f;
        lnv_canvas_stroke_rounded_rect(canvas, bounds, rad, &ss, &ring);
    }
}

static void demo_btn_clicked(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvStore *store = (LnvStore *)user;
    LnvValue v;
    float op = 1.0f;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (store == NULL) return;
    if (lnv_store_get(store, "card.opacity", &v) == LNV_OK && v.type == LNV_VALUE_FLOAT) {
        op = v.u.f > 0.75f ? 0.55f : 1.0f;
    }
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = op;
    (void)lnv_store_set(store, "card.opacity", &v);
}

int main(int argc, char **argv)
{
    uint32_t max_frames = 0u;
    bool software = false;
    int i;
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvWindow *win = NULL;
    LnvStore *store = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassId btn_cls = 0u;
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvResult r;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--software") == 0) {
            software = true;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            max_frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        }
    }

    r = lnv_context_create(NULL, &ctx);
    if (r != LNV_OK) return 1;

    if (software) gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    ad.app_name = "Lunivect hello-ui";
    ad.gpu = &gd;
    /* Pure UI app: callbacks.frame stays NULL (App clears to theme token "window.background"). */
    r = lnv_app_create(ctx, &ad, &app);
    if (r != LNV_OK) {
        fprintf(stderr, "hello-ui: lnv_app_create failed: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return 1;
    }

    wd.title = "Lunivect — hello-ui";
    wd.width = 640;
    wd.height = 400;
    wd.ui = true;
    wd.frame_mode = max_frames > 0u ? LNV_FRAME_CONTINUOUS : LNV_FRAME_ON_DEMAND;
    r = lnv_window_create(app, &wd, &win);
    if (r != LNV_OK) {
        fprintf(stderr, "hello-ui: lnv_window_create failed: %s\n", lnv_context_last_error(ctx));
        lnv_app_destroy(app);
        lnv_context_destroy(ctx);
        return 1;
    }

    ui = lnv_window_ui(win);
    r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT);
    if (r == LNV_OK) r = lnv_store_create(ctx, NULL, &store);
    if (r == LNV_OK) {
        static const LnvWidgetCallbacks btn_cb = {
            (uint32_t)sizeof(LnvWidgetCallbacks), NULL, NULL, NULL, NULL, demo_btn_draw, NULL, NULL, NULL, NULL
        };
        LnvWidgetClassDesc cd;
        memset(&cd, 0, sizeof(cd));
        cd.size = (uint32_t)sizeof(cd);
        cd.name = "HelloButton";
        cd.base = "Control";
        cd.content = LNV_CONTENT_NONE;
        cd.focusable = true;
        cd.semantic_role = LNV_ROLE_BUTTON;
        cd.state_size = sizeof(DemoButtonState);
        cd.state_align = LNV_ALIGNOF(DemoButtonState);
        cd.callbacks = &btn_cb;
        r = lnv_ui_register_widget(ui, &cd, &btn_cls);
    }

    if (r == LNV_OK) {
        LnvNode root = lnv_ui_root(ui);
        LnvNode col = {0u}, card = {0u}, btn = {0u};
        LnvValue v;
        LnvBindingDesc bd = lnv_binding_desc_default();
        if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK &&
            lnv_node_create(ui, LNV_WIDGET_STACK, &card) == LNV_OK &&
            lnv_node_create(ui, btn_cls, &btn) == LNV_OK) {
            (void)lnv_node_append(ui, root, col);
            (void)lnv_node_append(ui, col, card);
            (void)lnv_node_append(ui, col, btn);

            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_THICKNESS;
            v.u.thickness = lnv_thickness_all(24.0f);
            (void)lnv_node_set(ui, col, LNV_PROP_PADDING, &v);
            (void)lnv_node_set_float(ui, col, LNV_PROP_GAP, 16.0f);

            (void)lnv_node_set_length(ui, card, LNV_PROP_WIDTH, lnv_length_dp(320.0f));
            (void)lnv_node_set_length(ui, card, LNV_PROP_HEIGHT, lnv_length_dp(120.0f));
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_BRUSH;
            v.u.brush = lnv_paint_solid(lnv_color8(230u, 236u, 245u, 255u));
            (void)lnv_node_set(ui, card, LNV_PROP_BACKGROUND, &v);
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_CORNER_RADII;
            v.u.radii = lnv_corner_radii(12.0f);
            (void)lnv_node_set(ui, card, LNV_PROP_CORNER_RADIUS, &v);

            (void)lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(180.0f));
            (void)lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(44.0f));
            (void)lnv_node_set_enum(ui, btn, LNV_PROP_CURSOR, LNV_CURSOR_POINTER);
            (void)lnv_node_on(ui, btn, LNV_UI_EVENT_CLICK, 0u, demo_btn_clicked, store, NULL);

            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_FLOAT;
            v.u.f = 1.0f;
            (void)lnv_store_set(store, "card.opacity", &v);
            bd.model = lnv_store_model(store);
            bd.path = "card.opacity";
            bd.mode = LNV_BINDING_ONE_WAY;
            (void)lnv_node_bind(ui, card, LNV_PROP_OPACITY, &bd, NULL);
        }
    }

    if (r == LNV_OK) {
        if (max_frames > 0u) {
            bool quit = false;
            LnvAppCounters c;
            memset(&c, 0, sizeof(c));
            while (!quit && c.frames < max_frames) {
                r = lnv_app_poll(app, &quit);
                if (r != LNV_OK) break;
                lnv_app_counters(app, &c);
            }
        } else {
            r = lnv_app_run(app);
        }
    }

    lnv_window_destroy(win);
    lnv_store_destroy(store);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
    return r == LNV_OK ? 0 : 1;
}
