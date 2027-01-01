/*
 * The smallest application for Android that does something. docs/guides/10-android-app.md goes through it.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/app.h"
#include "lunivect/platform_android.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <stdio.h>

static LnvNode g_name, g_answer;

static void on_hello(LnvUi *ui, LnvUiEvent *event, void *user)
{
    const char *name = lnv_node_get_string(ui, g_name, LNV_PROP_TEXT, NULL);
    char text[256];
    (void)event;
    (void)user;
    (void)snprintf(text, sizeof(text), "Hello, %s!", name != NULL && name[0] != '\0' ? name : "world");
    (void)lnv_node_set_string(ui, g_answer, LNV_PROP_TEXT, text);
}

static LnvResult make_page(LnvUi *ui)
{
    LnvNode page = {0u}, title = {0u}, button = {0u};
    LnvValue around = lnv_value_thickness(lnv_thickness_all(24.0f));
    /* A widget has to be registered before it is made. */
    LnvResult r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);

    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &page);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &title);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &g_name);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &button);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &g_answer);
    if (r != LNV_OK) return r;

    (void)lnv_node_set(ui, page, LNV_PROP_PADDING, &around);
    (void)lnv_node_set_float(ui, page, LNV_PROP_GAP, 16.0f);
    (void)lnv_node_set_string(ui, title, LNV_PROP_TEXT, "Lunivect on Android");
    (void)lnv_node_set_float(ui, title, LNV_PROP_FONT_SIZE, 28.0f);
    (void)lnv_node_set_string(ui, g_name, LNV_PROP_PLACEHOLDER, "Your name");
    (void)lnv_node_set_string(ui, button, LNV_PROP_TEXT, "Say hello");
    r = lnv_node_on(ui, button, LNV_UI_EVENT_CLICK, 0, on_hello, NULL, NULL);

    if (r == LNV_OK) r = lnv_node_append(ui, page, title);
    if (r == LNV_OK) r = lnv_node_append(ui, page, g_name);
    if (r == LNV_OK) r = lnv_node_append(ui, page, button);
    if (r == LNV_OK) r = lnv_node_append(ui, page, g_answer);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), page);
    return r;
}

/* This is main() on Android, on a thread of its own. When the activity is closed, lnv_app_run returns; opened again, this may be called a
 * second time in the same process, so nothing may be left behind. */
void lnv_android_main(void *game_activity, const void *saved_state, size_t saved_state_size)
{
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvWindow *window = NULL;
    LnvAppDesc about = lnv_app_desc_default();
    LnvWindowDesc win = lnv_window_desc_default();
    LnvResult r = lnv_context_create(NULL, &ctx);
    (void)game_activity;
    (void)saved_state;
    (void)saved_state_size;

    if (r == LNV_OK) r = lnv_app_create(ctx, &about, &app);
    win.ui = true;                          /* the window draws an interface by itself */
    if (r == LNV_OK) r = lnv_window_create(app, &win, &window);
    if (r == LNV_OK) r = make_page(lnv_window_ui(window));
    if (r == LNV_OK) (void)lnv_app_run(app);

    lnv_window_destroy(window);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
}
