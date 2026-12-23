/*
 * Lunivect App - LnvMenuModel bridge & macOS NSMenu translator tests (RFC-0028 §2, T5-WB-02).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "app_internal.h"
#include "lunivect/ui_workbench.h"

#include <string.h>

/* Lock RFC-0028 LnvMenuModelItem limits to RFC-0026 LnvAppMenuItem limits. */
_Static_assert(LNV_MENU_MODEL_MAX_TOP_MENUS == LNV_APP_MENU_MAX_TOP_MENUS, "top menu limit mismatch");
_Static_assert(LNV_MENU_MODEL_MAX_DEPTH == LNV_APP_MENU_MAX_DEPTH, "depth limit mismatch");
_Static_assert(LNV_MENU_MODEL_MAX_ITEMS == LNV_APP_MENU_MAX_ITEMS, "item limit mismatch");
_Static_assert(LNV_MENU_MODEL_MAX_LABEL_BYTES == LNV_APP_MENU_MAX_LABEL_BYTES, "label limit mismatch");

static void amb_noop_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    LNV_UNUSED(user);
}

static void test_app_menu_role_alignment(void)
{
    /* Verify role range 0..19 matches RFC-0026 §7.3 LnvAppMenuRole constants. */
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_NONE, 0u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_ABOUT, 1u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_SETTINGS, 2u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_HIDE, 3u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_HIDE_OTHERS, 4u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_SHOW_ALL, 5u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_QUIT, 6u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_UNDO, 7u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_REDO, 8u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_CUT, 9u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_COPY, 10u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_PASTE, 11u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_SELECT_ALL, 12u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_MINIMIZE, 13u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_ZOOM, 14u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_CLOSE_WINDOW, 15u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_SERVICES, 16u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_WINDOW_MENU, 17u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_HELP_MENU, 18u);
    LNV_CHECK_EQ_U64(LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN, 19u);
    LNV_CHECK_EQ_INT(lnv_app_set_menu_model(NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
}

static void test_app_menu_macos_auto_relocation_and_shortcuts(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvContextDesc cd;
    LnvUiDesc ud;
    LnvCommand c_open = {0u}, c_two = {0u}, c_wrap = {0u}, c_dis = {0u};
    LnvCommandDesc cmd;
    LnvMenuModel *model = NULL;
    LnvMenuModelItem file_items[5], help_items[2], tools_items[3], win_items[1], tops[4];
    LnvAppMenuPlan_ plan;
    LnvAllocStats st;

    LNV_CHECK_OK(lnv_tracking_allocator_init(&tr, NULL));
    cd = lnv_context_desc_default();
    cd.allocator = &tr.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    ud = lnv_ui_desc_default();
    LNV_CHECK_OK(lnv_ui_create(ctx, &ud, &ui));

    cmd = lnv_command_desc_default();
    cmd.execute = amb_noop_;
    cmd.name = "file.open"; cmd.label = "&Open";
    cmd.shortcut.key = (LnvKey)'o'; cmd.shortcut.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cmd, &c_open));

    cmd = lnv_command_desc_default();
    cmd.execute = amb_noop_;
    cmd.name = "tools.chord"; cmd.label = "Two Chord";
    cmd.shortcut.key = (LnvKey)'k'; cmd.shortcut.mods = LNV_MOD_PRIMARY;
    cmd.shortcut_second.key = (LnvKey)'s'; cmd.shortcut_second.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cmd, &c_two));

    cmd = lnv_command_desc_default();
    cmd.execute = amb_noop_;
    cmd.name = "view.wrap"; cmd.label = "Word Wrap";
    cmd.checkable = true; cmd.checked = true;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cmd, &c_wrap));

    cmd = lnv_command_desc_default();
    cmd.execute = amb_noop_;
    cmd.name = "tools.disabled"; cmd.label = "Disabled Op";
    cmd.shortcut.key = (LnvKey)'o'; cmd.shortcut.mods = LNV_MOD_PRIMARY; /* file.open has it already */
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cmd, &c_dis));
    lnv_ui_command_set_enabled(ui, c_dis, false);

    /* Set a secondary chord on view.wrap; only chords[0] should be mapped (and chords[0] is single). */
    memset(file_items, 0, sizeof(file_items));
    file_items[0].kind = LNV_MENU_MODEL_COMMAND; file_items[0].command_name = "file.open";
    file_items[1].kind = LNV_MENU_MODEL_SEPARATOR;
    file_items[2].kind = LNV_MENU_MODEL_COMMAND; file_items[2].role = LNV_APP_MENU_ROLE_SETTINGS; file_items[2].label_utf8 = "&Settings...";
    file_items[3].kind = LNV_MENU_MODEL_SEPARATOR;
    file_items[4].kind = LNV_MENU_MODEL_COMMAND; file_items[4].role = LNV_APP_MENU_ROLE_QUIT; file_items[4].label_utf8 = "&Quit";

    memset(help_items, 0, sizeof(help_items));
    help_items[0].kind = LNV_MENU_MODEL_COMMAND; help_items[0].role = LNV_APP_MENU_ROLE_ABOUT; help_items[0].label_utf8 = "About MyStudio";
    help_items[1].kind = LNV_MENU_MODEL_SEPARATOR;

    memset(tools_items, 0, sizeof(tools_items));
    tools_items[0].kind = LNV_MENU_MODEL_COMMAND; tools_items[0].command_name = "tools.chord";
    tools_items[1].kind = LNV_MENU_MODEL_COMMAND; tools_items[1].command_name = "view.wrap";
    tools_items[2].kind = LNV_MENU_MODEL_COMMAND; tools_items[2].command_name = "tools.disabled";

    memset(win_items, 0, sizeof(win_items));
    win_items[0].kind = LNV_MENU_MODEL_COMMAND; win_items[0].label_utf8 = "Win Only"; win_items[0].command_name = "tools.disabled";

    memset(tops, 0, sizeof(tops));
    tops[0].kind = LNV_MENU_MODEL_SUBMENU; tops[0].label_utf8 = "&File"; tops[0].children = file_items; tops[0].child_count = 5u;
    tops[1].kind = LNV_MENU_MODEL_SUBMENU; tops[1].label_utf8 = "&Help"; tops[1].children = help_items; tops[1].child_count = 2u;
    tops[2].kind = LNV_MENU_MODEL_SUBMENU; tops[2].label_utf8 = "&Tools && More"; tops[2].children = tools_items; tops[2].child_count = 3u;
    tops[3].kind = LNV_MENU_MODEL_SUBMENU; tops[3].label_utf8 = "WinOnly"; tops[3].platform_mask = LNV_MENU_PLAT_WINDOWS;
    tops[3].children = win_items; tops[3].child_count = 1u;

    LNV_CHECK_OK(lnv_menu_model_create(ctx, tops, 4u, &model));
    LNV_CHECK_OK(lnv_app_menu_translate_model_(&tr.iface, model, ui, "MyStudio", &plan));
    LNV_CHECK(plan.auto_app_menu_added);
    /* Expect 3 top menus: [MyStudio, File, Tools & More]. Help dropped (emptied), WinOnly filtered. */
    LNV_CHECK_EQ_U64(plan.top_count, 3u);
    LNV_CHECK(strcmp(plan.top_menus[0].label_utf8, "MyStudio") == 0);
    LNV_CHECK(strcmp(plan.top_menus[1].label_utf8, "File") == 0);
    LNV_CHECK(strcmp(plan.top_menus[2].label_utf8, "Tools & More") == 0); /* && unescaped */

    /* Auto app menu order: About | sep | Settings | sep | Services | sep | Hide | Hide Others | Show All | sep | Quit */
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_count, 11u);
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[0].role, LNV_APP_MENU_ROLE_ABOUT);
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[1].kind, LNV_APP_MENU_ITEM_SEPARATOR);
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[2].role, LNV_APP_MENU_ROLE_SETTINGS);
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[2].shortcut.key, (LnvKey)',');
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[2].shortcut.mods, LNV_MOD_SUPER);
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[4].role, LNV_APP_MENU_ROLE_SERVICES);
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[4].kind, LNV_APP_MENU_ITEM_SUBMENU);
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[6].role, LNV_APP_MENU_ROLE_HIDE);
    LNV_CHECK(strcmp(plan.top_menus[0].submenu_items[6].label_utf8, "Hide MyStudio") == 0);
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[7].role, LNV_APP_MENU_ROLE_HIDE_OTHERS);
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[8].role, LNV_APP_MENU_ROLE_SHOW_ALL);
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[10].role, LNV_APP_MENU_ROLE_QUIT);
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[10].item_id, 0u);
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[10].shortcut.key, (LnvKey)'q');
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_items[10].shortcut.mods, LNV_MOD_SUPER);

    /* File menu has ONLY Open with trailing separators collapsed and LNV_MOD_PRIMARY -> LNV_MOD_SUPER. */
    LNV_CHECK_EQ_U64(plan.top_menus[1].submenu_count, 1u);
    LNV_CHECK(strcmp(plan.top_menus[1].submenu_items[0].label_utf8, "Open") == 0);
    LNV_CHECK_EQ_U64(plan.top_menus[1].submenu_items[0].shortcut.key, (LnvKey)'o');
    LNV_CHECK_EQ_U64(plan.top_menus[1].submenu_items[0].shortcut.mods, LNV_MOD_SUPER);

    /* Tools & More: two-chord skipped, checkable -> CHECKBOX checked=true, disabled -> enabled=false. */
    LNV_CHECK_EQ_U64(plan.top_menus[2].submenu_count, 3u);
    LNV_CHECK_EQ_U64(plan.top_menus[2].submenu_items[0].shortcut.key, LNV_KEY_UNKNOWN);
    LNV_CHECK_EQ_U64(plan.top_menus[2].submenu_items[1].kind, LNV_APP_MENU_ITEM_CHECKBOX);
    LNV_CHECK(plan.top_menus[2].submenu_items[1].checked);
    LNV_CHECK(!plan.top_menus[2].submenu_items[2].enabled);
    LNV_CHECK_EQ_U64(plan.top_menus[2].submenu_items[2].shortcut.key, LNV_KEY_UNKNOWN); /* AppKit would take the first */

    lnv_app_menu_plan_destroy_(&plan);
    lnv_menu_model_destroy(model);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_app_menu_macos_custom_app_menu_preserved(void)
{
    LnvTrackingAllocator tr;
    LnvMenuModel *model = NULL;
    LnvContext *ctx = NULL;
    LnvContextDesc cd;
    LnvMenuModelItem app_items[3], tops[1];
    LnvAppMenuPlan_ plan;
    LnvAllocStats st;

    LNV_CHECK_OK(lnv_tracking_allocator_init(&tr, NULL));
    cd = lnv_context_desc_default();
    cd.allocator = &tr.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));

    memset(app_items, 0, sizeof(app_items));
    app_items[0].kind = LNV_MENU_MODEL_COMMAND; app_items[0].role = LNV_APP_MENU_ROLE_ABOUT; app_items[0].label_utf8 = "About Custom";
    app_items[1].kind = LNV_MENU_MODEL_SUBMENU; app_items[1].role = LNV_APP_MENU_ROLE_SERVICES; app_items[1].label_utf8 = "Services";
    app_items[2].kind = LNV_MENU_MODEL_COMMAND; app_items[2].role = LNV_APP_MENU_ROLE_QUIT; app_items[2].label_utf8 = "Quit Custom";
    memset(tops, 0, sizeof(tops));
    tops[0].kind = LNV_MENU_MODEL_SUBMENU; tops[0].label_utf8 = "CustomApp"; tops[0].children = app_items; tops[0].child_count = 3u;

    LNV_CHECK_OK(lnv_menu_model_create(ctx, tops, 1u, &model));
    LNV_CHECK_OK(lnv_app_menu_translate_model_(&tr.iface, model, NULL, "FallbackName", &plan));
    LNV_CHECK(!plan.auto_app_menu_added);
    LNV_CHECK_EQ_U64(plan.top_count, 1u);
    LNV_CHECK(strcmp(plan.top_menus[0].label_utf8, "CustomApp") == 0);
    LNV_CHECK_EQ_U64(plan.top_menus[0].submenu_count, 3u);

    lnv_app_menu_plan_destroy_(&plan);
    lnv_menu_model_destroy(model);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

LNV_TEST_SUITE(app_menu) = {
    {"app.menu.role_alignment", test_app_menu_role_alignment},
    {"app.menu.macos_auto_relocation_and_shortcuts", test_app_menu_macos_auto_relocation_and_shortcuts},
    {"app.menu.macos_custom_app_menu_preserved", test_app_menu_macos_custom_app_menu_preserved},
};
LNV_TEST_SUITE_COUNT(app_menu);
