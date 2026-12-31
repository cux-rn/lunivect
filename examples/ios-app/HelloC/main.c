/*
 * The smallest application for iOS that does something, in C. HelloSwift/main.swift is the same in Swift; docs/guides/09-ios-app.md goes
 * through both of them.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/app.h"
#include "lunivect/platform_ios.h"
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
    snprintf(text, sizeof(text), "Hello, %s!", name != NULL && name[0] != '\0' ? name : "world");
    lnv_node_set_string(ui, g_answer, LNV_PROP_TEXT, text);
}

static LnvResult make_page(LnvUi *ui)
{
    LnvNode page = {0u}, title = {0u}, button = {0u};
    LnvValue around = lnv_value_thickness(lnv_thickness_all(24.0f));
    /* A widget has to be registered before it is made. Those that are not do not come into the program. */
    LnvResult r = lnv_ui_register_widget_column(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_text(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_text_field(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_button(ui);

    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &page);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &title);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &g_name);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &button);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &g_answer);
    if (r != LNV_OK) return r;

    lnv_node_set(ui, page, LNV_PROP_PADDING, &around);
    lnv_node_set_float(ui, page, LNV_PROP_GAP, 16.0f);
    lnv_node_set_string(ui, title, LNV_PROP_TEXT, "Lunivect in C");
    lnv_node_set_float(ui, title, LNV_PROP_FONT_SIZE, 28.0f);
    lnv_node_set_string(ui, g_name, LNV_PROP_PLACEHOLDER, "Your name");
    lnv_node_set_string(ui, button, LNV_PROP_TEXT, "Say hello");
    r = lnv_node_on(ui, button, LNV_UI_EVENT_CLICK, 0, on_hello, NULL, NULL);

    if (r == LNV_OK) r = lnv_node_append(ui, page, title);
    if (r == LNV_OK) r = lnv_node_append(ui, page, g_name);
    if (r == LNV_OK) r = lnv_node_append(ui, page, button);
    if (r == LNV_OK) r = lnv_node_append(ui, page, g_answer);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), page);
    return r;
}

/* Called once, when the application comes to the front for the first time. */
static LnvResult create_app(void *user, LnvApp **out_app)
{
    LnvContext *ctx = NULL;
    LnvWindow *window = NULL;
    LnvAppDesc app = lnv_app_desc_default();
    LnvWindowDesc win = lnv_window_desc_default();
    LnvResult r = lnv_context_create(NULL, &ctx);
    (void)user;
    if (r == LNV_OK) r = lnv_app_create(ctx, &app, out_app);
    win.ui = true;                          /* the window draws an interface by itself */
    if (r == LNV_OK) r = lnv_window_create(*out_app, &win, &window);
    if (r == LNV_OK) r = make_page(lnv_window_ui(window));
    return r;
}

int main(int argc, char **argv)
{
    return lnv_ios_main(argc, argv, create_app, NULL, NULL) == LNV_OK ? 0 : 1;
}
