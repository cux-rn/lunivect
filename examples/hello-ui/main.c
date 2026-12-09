/*
 * Lunivect example: hello-ui (T2-APP-02 / T2-UI-02, RFC-0011 §15.1–§15.2).
 * SPDX-License-Identifier: MIT
 *
 * Pure UI standalone window hosted by Lunivect::App (callbacks.frame = NULL, LnvWindowDesc::ui = true):
 *   - Built-in Light/Dark theme following the system preference;
 *   - Custom title bar (LNV_PLATFORM_WINDOW_CUSTOM_CHROME) with minimize / maximize / close Button + Icon
 *     controls bound to App's pre-registered window.minimize / window.maximize / window.close commands
 *     via lnv_ui_find_command (RFC-0011 §7.4, §15.2);
 *   - Built-in Window, Panel, Text, Icon, and Button widgets + LnvStore data binding;
 *   - On-demand scheduling (sleeps with 0 wakeups when idle).
 *
 * Options: --frames N (exit after N frames), --software (software GPU device).
 */
#include "lunivect/app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void demo_toggle_clicked(LnvUi *ui, LnvUiEvent *ev, void *user)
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

static LnvNode make_chrome_button(LnvUi *ui, const char *icon_name, const char *cmd_name, LnvWindowHit chrome_hit)
{
    LnvNode btn = {0u}, ico = {0u};
    LnvNode null_scope = {0u};
    LnvCommand cmd = {0u};
    LnvValue v;
    if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) != LNV_OK) return btn;
    (void)lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(36.0f));
    (void)lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(32.0f));
    (void)lnv_node_set_enum(ui, btn, LNV_PROP_VARIANT, 2u); /* ghost */
    (void)lnv_node_set_enum(ui, btn, LNV_PROP_WINDOW_CHROME, chrome_hit);
    if (lnv_ui_find_command(ui, cmd_name, null_scope, &cmd) == LNV_OK) {
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_COMMAND;
        v.u.command = cmd;
        (void)lnv_node_set(ui, btn, LNV_PROP_COMMAND, &v);
    }
    if (lnv_node_create(ui, LNV_WIDGET_ICON, &ico) == LNV_OK) {
        (void)lnv_node_set_string(ui, ico, LNV_PROP_ICON_NAME, icon_name);
        (void)lnv_node_set_float(ui, ico, LNV_PROP_ICON_SIZE, 14.0f);
        (void)lnv_node_append(ui, btn, ico);
    }
    return btn;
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
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_CUSTOM_CHROME;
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
    if (r == LNV_OK) r = lnv_ui_register_widget_window(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_panel(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_text(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_icon(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_button(ui);
    if (r == LNV_OK) r = lnv_store_create(ctx, NULL, &store);

    if (r == LNV_OK) {
        LnvNode root = lnv_ui_root(ui);
        LnvNode win_node = {0u}, outer_col = {0u}, titlebar = {0u}, title_txt = {0u}, spacer = {0u};
        LnvNode body = {0u}, card = {0u}, card_txt = {0u}, btn = {0u};
        LnvNode min_b, max_b, close_b;
        LnvValue v;
        LnvBindingDesc bd = lnv_binding_desc_default();

        if (lnv_node_create(ui, LNV_WIDGET_WINDOW, &win_node) == LNV_OK &&
            lnv_node_create(ui, LNV_WIDGET_COLUMN, &outer_col) == LNV_OK &&
            lnv_node_create(ui, LNV_WIDGET_ROW, &titlebar) == LNV_OK &&
            lnv_node_create(ui, LNV_WIDGET_TEXT, &title_txt) == LNV_OK &&
            lnv_node_create(ui, LNV_WIDGET_STACK, &spacer) == LNV_OK &&
            lnv_node_create(ui, LNV_WIDGET_COLUMN, &body) == LNV_OK &&
            lnv_node_create(ui, LNV_WIDGET_PANEL, &card) == LNV_OK &&
            lnv_node_create(ui, LNV_WIDGET_TEXT, &card_txt) == LNV_OK &&
            lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK) {
            (void)lnv_node_set_string(ui, win_node, LNV_PROP_TITLE, "Lunivect — hello-ui");
            (void)lnv_node_append(ui, root, win_node);
            (void)lnv_node_append(ui, win_node, outer_col);
            (void)lnv_node_append(ui, outer_col, titlebar);
            (void)lnv_node_append(ui, outer_col, body);

            /* Custom titlebar with caption drag region + minimize / maximize / close buttons. */
            (void)lnv_node_set_length(ui, titlebar, LNV_PROP_HEIGHT, lnv_length_dp(36.0f));
            (void)lnv_node_set_enum(ui, titlebar, LNV_PROP_WINDOW_CHROME, LNV_WINDOW_HIT_CAPTION);
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_THICKNESS;
            v.u.thickness = lnv_thickness(12.0f, 2.0f, 4.0f, 2.0f);
            (void)lnv_node_set(ui, titlebar, LNV_PROP_PADDING, &v);
            (void)lnv_node_set_enum(ui, titlebar, LNV_PROP_CROSS_ALIGN, 1u); /* center */

            (void)lnv_node_set_string(ui, title_txt, LNV_PROP_TEXT, "Lunivect — hello-ui");
            (void)lnv_node_set_length(ui, spacer, LNV_PROP_WIDTH, lnv_length_fill(1.0f));
            min_b = make_chrome_button(ui, "minimize", "window.minimize", LNV_WINDOW_HIT_MINIMIZE);
            max_b = make_chrome_button(ui, "maximize", "window.maximize", LNV_WINDOW_HIT_MAXIMIZE);
            close_b = make_chrome_button(ui, "close", "window.close", LNV_WINDOW_HIT_CLOSE);
            (void)lnv_node_append(ui, titlebar, title_txt);
            (void)lnv_node_append(ui, titlebar, spacer);
            (void)lnv_node_append(ui, titlebar, min_b);
            (void)lnv_node_append(ui, titlebar, max_b);
            (void)lnv_node_append(ui, titlebar, close_b);

            /* Main body: themed Panel card + primary Button bound to LnvStore. */
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_THICKNESS;
            v.u.thickness = lnv_thickness_all(24.0f);
            (void)lnv_node_set(ui, body, LNV_PROP_PADDING, &v);
            (void)lnv_node_set_float(ui, body, LNV_PROP_GAP, 16.0f);

            (void)lnv_node_set_length(ui, card, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_THICKNESS;
            v.u.thickness = lnv_thickness_all(16.0f);
            (void)lnv_node_set(ui, card, LNV_PROP_PADDING, &v);
            (void)lnv_node_set_string(ui, card_txt, LNV_PROP_TEXT, "Hello from Lunivect UI!");
            (void)lnv_node_append(ui, card, card_txt);

            (void)lnv_node_set_string(ui, btn, LNV_PROP_TEXT, "Toggle Opacity");
            (void)lnv_node_set_enum(ui, btn, LNV_PROP_VARIANT, 0u); /* primary */
            (void)lnv_node_set_enum(ui, btn, LNV_PROP_CURSOR, LNV_CURSOR_POINTER);
            (void)lnv_node_on(ui, btn, LNV_UI_EVENT_CLICK, 0u, demo_toggle_clicked, store, NULL);

            (void)lnv_node_append(ui, body, card);
            (void)lnv_node_append(ui, body, btn);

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
