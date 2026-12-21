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

/* Each helper below returns the first error; nodes it created stay owned by `ui` and go with lnv_ui_destroy. */
static LnvResult make_chrome_button(LnvUi *ui, const char *icon_name, const char *cmd_name, LnvWindowHit chrome_hit,
                                    LnvNode *out_btn)
{
    LnvNode btn = {0u}, ico = {0u};
    LnvNode null_scope = {0u};
    LnvCommand cmd = {0u};
    LnvValue v;
    LnvResult r;
    r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn);
    if (r != LNV_OK) return r;
    r = lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(36.0f));
    if (r == LNV_OK) r = lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(32.0f));
    if (r == LNV_OK) r = lnv_node_set_enum(ui, btn, LNV_PROP_VARIANT, 2u); /* ghost */
    if (r == LNV_OK) r = lnv_node_set_enum(ui, btn, LNV_PROP_WINDOW_CHROME, chrome_hit);
    /* App registers window.minimize / window.maximize / window.close for every window. */
    if (r == LNV_OK) r = lnv_ui_find_command(ui, cmd_name, null_scope, &cmd);
    if (r == LNV_OK) {
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_COMMAND;
        v.u.command = cmd;
        r = lnv_node_set(ui, btn, LNV_PROP_COMMAND, &v);
    }
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_ICON, &ico);
    if (r == LNV_OK) r = lnv_node_set_string(ui, ico, LNV_PROP_ICON_NAME, icon_name);
    if (r == LNV_OK) r = lnv_node_set_float(ui, ico, LNV_PROP_ICON_SIZE, 14.0f);
    if (r == LNV_OK) r = lnv_node_append(ui, btn, ico);
    if (r == LNV_OK) *out_btn = btn;
    return r;
}

static LnvResult set_padding(LnvUi *ui, LnvNode node, LnvThickness t)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = t;
    return lnv_node_set(ui, node, LNV_PROP_PADDING, &v);
}

/* Window > Column > { custom titlebar Row, body Column > { Panel card, Button } }. */
static LnvResult build_ui(LnvUi *ui, LnvStore *store)
{
    LnvNode root = lnv_ui_root(ui);
    LnvNode win_node = {0u}, outer_col = {0u}, titlebar = {0u}, title_txt = {0u}, spacer = {0u};
    LnvNode body = {0u}, card = {0u}, card_txt = {0u}, btn = {0u};
    LnvNode min_b = {0u}, max_b = {0u}, close_b = {0u};
    LnvValue v;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvResult r;

    r = lnv_node_create(ui, LNV_WIDGET_WINDOW, &win_node);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &outer_col);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_ROW, &titlebar);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &title_txt);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_STACK, &spacer);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &body);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_PANEL, &card);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &card_txt);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn);
    if (r != LNV_OK) return r;

    r = lnv_node_set_string(ui, win_node, LNV_PROP_TITLE, "Lunivect — hello-ui");
    if (r == LNV_OK) r = lnv_node_append(ui, root, win_node);
    if (r == LNV_OK) r = lnv_node_append(ui, win_node, outer_col);
    if (r == LNV_OK) r = lnv_node_append(ui, outer_col, titlebar);
    if (r == LNV_OK) r = lnv_node_append(ui, outer_col, body);
    if (r != LNV_OK) return r;

    /* Custom titlebar with caption drag region + minimize / maximize / close buttons. */
    r = lnv_node_set_length(ui, titlebar, LNV_PROP_HEIGHT, lnv_length_dp(36.0f));
    if (r == LNV_OK) r = lnv_node_set_enum(ui, titlebar, LNV_PROP_WINDOW_CHROME, LNV_WINDOW_HIT_CAPTION);
    if (r == LNV_OK) r = set_padding(ui, titlebar, lnv_thickness(12.0f, 2.0f, 4.0f, 2.0f));
    if (r == LNV_OK) r = lnv_node_set_enum(ui, titlebar, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_CENTER);
    if (r == LNV_OK) r = lnv_node_set_string(ui, title_txt, LNV_PROP_TEXT, "Lunivect — hello-ui");
    if (r == LNV_OK) r = lnv_node_set_length(ui, spacer, LNV_PROP_WIDTH, lnv_length_fill(1.0f));
    if (r == LNV_OK) r = make_chrome_button(ui, "minimize", "window.minimize", LNV_WINDOW_HIT_MINIMIZE, &min_b);
    if (r == LNV_OK) r = make_chrome_button(ui, "maximize", "window.maximize", LNV_WINDOW_HIT_MAXIMIZE, &max_b);
    if (r == LNV_OK) r = make_chrome_button(ui, "close", "window.close", LNV_WINDOW_HIT_CLOSE, &close_b);
    if (r == LNV_OK) r = lnv_node_append(ui, titlebar, title_txt);
    if (r == LNV_OK) r = lnv_node_append(ui, titlebar, spacer);
    if (r == LNV_OK) r = lnv_node_append(ui, titlebar, min_b);
    if (r == LNV_OK) r = lnv_node_append(ui, titlebar, max_b);
    if (r == LNV_OK) r = lnv_node_append(ui, titlebar, close_b);
    if (r != LNV_OK) return r;

    /* Main body: themed Panel card + primary Button bound to LnvStore. */
    r = set_padding(ui, body, lnv_thickness_all(24.0f));
    if (r == LNV_OK) r = lnv_node_set_float(ui, body, LNV_PROP_GAP, 16.0f);
    if (r == LNV_OK) r = lnv_node_set_length(ui, card, LNV_PROP_WIDTH, lnv_length_dp(360.0f));
    if (r == LNV_OK) r = set_padding(ui, card, lnv_thickness_all(16.0f));
    if (r == LNV_OK) r = lnv_node_set_string(ui, card_txt, LNV_PROP_TEXT, "Hello from Lunivect UI!");
    if (r == LNV_OK) r = lnv_node_append(ui, card, card_txt);
    if (r == LNV_OK) r = lnv_node_set_string(ui, btn, LNV_PROP_TEXT, "Toggle Opacity");
    if (r == LNV_OK) r = lnv_node_set_enum(ui, btn, LNV_PROP_VARIANT, 0u); /* primary */
    if (r == LNV_OK) r = lnv_node_set_enum(ui, btn, LNV_PROP_CURSOR, LNV_CURSOR_POINTER);
    if (r == LNV_OK) r = lnv_node_on(ui, btn, LNV_UI_EVENT_CLICK, 0u, demo_toggle_clicked, store, NULL);
    if (r == LNV_OK) r = lnv_node_append(ui, body, card);
    if (r == LNV_OK) r = lnv_node_append(ui, body, btn);
    if (r != LNV_OK) return r;

    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = 1.0f;
    r = lnv_store_set(store, "card.opacity", &v);
    if (r != LNV_OK) return r;
    bd.model = lnv_store_model(store);
    bd.path = "card.opacity";
    bd.mode = LNV_BINDING_ONE_WAY;
    return lnv_node_bind(ui, card, LNV_PROP_OPACITY, &bd, NULL);
}

int main(int argc, char **argv)
{
    uint32_t max_frames = 0u;
    bool software = false;
    int i;
    const char *step = "";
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
    if (r != LNV_OK) {
        fprintf(stderr, "hello-ui: lnv_context_create: %s\n", lnv_result_name(r));
        return 1;   /* no context to ask for details */
    }

    if (software) gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    ad.app_name = "Lunivect hello-ui";
    ad.gpu = &gd;
    /* Pure UI app: callbacks.frame stays NULL (App clears to theme token "window.background"). */
    step = "lnv_app_create";
    r = lnv_app_create(ctx, &ad, &app);
    if (r != LNV_OK) goto fail;

    wd.title = "Lunivect — hello-ui";
    wd.width = 640;
    wd.height = 400;
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_CUSTOM_CHROME;
    wd.ui = true;
    wd.frame_mode = max_frames > 0u ? LNV_FRAME_CONTINUOUS : LNV_FRAME_ON_DEMAND;
    step = "lnv_window_create";
    r = lnv_window_create(app, &wd, &win);
    if (r != LNV_OK) goto fail;

    ui = lnv_window_ui(win);
    step = "registering widgets";
    r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT);
    if (r == LNV_OK) r = lnv_ui_register_widget_window(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_panel(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_text(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_icon(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_button(ui);
    if (r != LNV_OK) goto fail;
    step = "lnv_store_create";
    r = lnv_store_create(ctx, NULL, &store);
    if (r != LNV_OK) goto fail;
    step = "building the UI tree";
    r = build_ui(ui, store);
    if (r != LNV_OK) goto fail;

    if (max_frames > 0u) {
        bool quit = false;
        LnvAppCounters c;
        memset(&c, 0, sizeof(c));
        step = "lnv_app_poll";
        while (!quit && c.frames < max_frames) {
            r = lnv_app_poll(app, &quit);
            if (r != LNV_OK) goto fail;
            lnv_app_counters(app, &c);
        }
    } else {
        step = "lnv_app_run";
        r = lnv_app_run(app);
        if (r != LNV_OK) goto fail;
    }
    goto cleanup;

fail:
    fprintf(stderr, "hello-ui: %s: %s: %s\n", step, lnv_result_name(r), lnv_context_last_error(ctx));

cleanup:
    lnv_window_destroy(win);
    lnv_store_destroy(store);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
    return r == LNV_OK ? 0 : 1;
}
