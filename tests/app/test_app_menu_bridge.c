/*
 * Lunivect App - LnvMenuModel bridge & macOS NSMenu translator tests (RFC-0028 §2, T5-WB-02).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "app_internal.h"
#include "lunivect/ui_workbench.h"

#include <stdio.h>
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

/* The name of the app is not a label: '&' stands for itself. A long one is cut between two characters, with room for
 * "Hide " before it, or the platform would refuse the whole menu. */
static void test_app_menu_macos_app_name(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvMenuModel *model = NULL;
    LnvMenuModelItem file, top;
    char name[300], hide[310];
    uint32_t i, lead;

    LNV_CHECK_OK(lnv_tracking_allocator_init(&tr, NULL));
    cd.allocator = &tr.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    memset(&file, 0, sizeof(file));
    file.kind = LNV_MENU_MODEL_COMMAND; file.role = LNV_APP_MENU_ROLE_ABOUT; file.label_utf8 = "About";
    memset(&top, 0, sizeof(top));
    top.kind = LNV_MENU_MODEL_SUBMENU; top.label_utf8 = "&File"; top.children = &file; top.child_count = 1u;
    LNV_CHECK_OK(lnv_menu_model_create(ctx, &top, 1u, &model));

    for (lead = 0u; lead < 4u; ++lead) {
        LnvAppMenuPlan_ plan;
        const LnvAppMenuItem *app_menu;
        bool found = false;
        size_t n;
        if (lead == 3u) {
            (void)snprintf(name, sizeof(name), "%s", "Q&A && Co &");
        } else { /* `lead` letters and 90 times U+4E2D: each alignment of the end */
            memset(name, 'x', lead);
            for (i = 0u; i < 90u; ++i) memcpy(name + lead + 3u * i, "\xE4\xB8\xAD", 3u);
            name[lead + 270u] = '\0';
        }
        LNV_CHECK_OK(lnv_app_menu_translate_model_(&tr.iface, model, NULL, name, &plan));
        LNV_REQUIRE(plan.auto_app_menu_added && plan.top_count >= 1u);
        app_menu = &plan.top_menus[0];
        n = strlen(app_menu->label_utf8);
        LNV_CHECK_EQ_U64(n, lead == 3u ? strlen(name) : lead + (LNV_APP_MENU_MAX_LABEL_BYTES - lead) / 3u * 3u);
        LNV_CHECK(memcmp(app_menu->label_utf8, name, n) == 0);
        for (i = 0u; i < app_menu->submenu_count; ++i) {
            const char *label = app_menu->submenu_items[i].label_utf8;
            if (app_menu->submenu_items[i].role != LNV_APP_MENU_ROLE_HIDE) continue;
            found = true;
            (void)snprintf(hide, sizeof(hide), "Hide %s", name);
            n = strlen(label);
            LNV_CHECK_EQ_U64(n, lead == 3u ? strlen(hide) : 5u + lead + (LNV_APP_MENU_MAX_LABEL_BYTES - 5u - lead) / 3u * 3u);
            LNV_CHECK(memcmp(label, hide, n) == 0);
        }
        LNV_CHECK(found);
        lnv_app_menu_plan_destroy_(&plan);
    }
    lnv_menu_model_destroy(model);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tr);
}

/* Copy in the native menu while different widgets have the focus: a text control always, a widget of the application with `event` of
 * its own if no command is there that says otherwise, anything else only with a command (RFC-0043 §10.3). */
static bool amb_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    LNV_UNUSED(ev);
    return false;
}
static void test_app_menu_macos_edit_items(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvMenuModel *model = NULL;
    LnvMenuModelItem copy, top;
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId own = 0u, plain = 0u;
    LnvCommandDesc cmd = lnv_command_desc_default();
    LnvCommand c = {0u};
    int who, state;

    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    LNV_CHECK_OK(lnv_ui_create(ctx, &ud, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    d.name = "AmbPlain";
    d.focusable = true;
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &plain));
    cb.event = amb_event_;
    d.name = "AmbOwn";
    d.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &own));
    memset(&copy, 0, sizeof(copy));
    copy.kind = LNV_MENU_MODEL_COMMAND; copy.role = LNV_APP_MENU_ROLE_COPY; copy.command_name = "edit.copy";
    memset(&top, 0, sizeof(top));
    top.kind = LNV_MENU_MODEL_SUBMENU; top.label_utf8 = "&Edit"; top.children = &copy; top.child_count = 1u;
    LNV_CHECK_OK(lnv_menu_model_create(ctx, &top, 1u, &model));
    cmd.name = "edit.copy";
    cmd.execute = amb_noop_;
    for (state = 0; state < 3; ++state) { /* no command, one that is off, one that is on */
        if (state == 1) LNV_CHECK_OK(lnv_ui_command_create(ui, &cmd, &c));
        if (state > 0) lnv_ui_command_set_enabled(ui, c, state == 2);
        for (who = 0; who < 4; ++who) {
            static const bool want[3][4] = {{false, false, true, true}, {false, false, false, true}, {true, true, true, true}};
            LnvAppMenuPlan_ plan;
            LnvNode n = {0u};
            uint32_t i;
            bool found = false;
            if (who > 0) {
                LNV_CHECK_OK(lnv_node_create(ui, who == 1 ? plain : who == 2 ? own : LNV_WIDGET_TEXT_FIELD, &n));
                LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), n));
                LNV_CHECK_OK(lnv_node_focus(ui, n, LNV_FOCUS_PROGRAM));
            }
            LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, n.id);
            LNV_CHECK_OK(lnv_app_menu_translate_model_(lnv_context_allocator(ctx), model, ui, "App", &plan));
            for (i = 0u; i < plan.top_count; ++i) {
                const LnvAppMenuItem *t = &plan.top_menus[i];
                if (t->submenu_count != 1u || t->submenu_items[0].role != LNV_APP_MENU_ROLE_COPY) continue;
                found = true;
                if (t->submenu_items[0].enabled != want[state][who]) printf("state %d, widget %d\n", state, who);
                LNV_CHECK_EQ_INT(t->submenu_items[0].enabled, want[state][who]);
            }
            LNV_CHECK(found);
            lnv_app_menu_plan_destroy_(&plan);
            if (who > 0) lnv_node_destroy(ui, n);
        }
    }
    lnv_menu_model_destroy(model);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static const LnvAppMenuItem *amb_find_in_level_(const LnvAppMenuItem *items, uint32_t count, const char *label)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        const LnvAppMenuItem *hit;
        if (items[i].label_utf8 != NULL && strcmp(items[i].label_utf8, label) == 0) return &items[i];
        hit = amb_find_in_level_(items[i].submenu_items, items[i].submenu_count, label);
        if (hit != NULL) return hit;
    }
    return NULL;
}

/* KI-1284 case 1: inner-scope command wins shortcut over earlier global command in the menu. */
static void test_app_menu_ki1284_shortcut_inner_scope_wins(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode editor = {0u};
    LnvCommand c_global = {0u}, c_editor = {0u};
    LnvCommandDesc cd;
    LnvMenuModel *model = NULL;
    LnvMenuModelItem items[2], top;
    LnvAppMenuPlan_ plan;
    const LnvAppMenuItem *it_global, *it_editor;

    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_CHECK_OK(lnv_ui_create(ctx, NULL, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &editor));
    LNV_CHECK_OK(lnv_node_set_bool(ui, editor, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), editor));
    LNV_CHECK_OK(lnv_node_focus(ui, editor, LNV_FOCUS_PROGRAM));

    cd = lnv_command_desc_default();
    cd.execute = amb_noop_;
    cd.name = "global.dup"; cd.label = "Global Dup";
    cd.shortcut.key = (LnvKey)'d'; cd.shortcut.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_global));

    cd = lnv_command_desc_default();
    cd.execute = amb_noop_;
    cd.name = "editor.dup"; cd.label = "Editor Dup";
    cd.scope = editor;
    cd.shortcut.key = (LnvKey)'d'; cd.shortcut.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_editor));

    memset(items, 0, sizeof(items));
    items[0].kind = LNV_MENU_MODEL_COMMAND; items[0].command_name = "global.dup";
    items[1].kind = LNV_MENU_MODEL_COMMAND; items[1].command_name = "editor.dup";
    memset(&top, 0, sizeof(top));
    top.kind = LNV_MENU_MODEL_SUBMENU; top.label_utf8 = "Edit"; top.children = items; top.child_count = 2u;
    LNV_CHECK_OK(lnv_menu_model_create(ctx, &top, 1u, &model));

    LNV_CHECK_OK(lnv_app_menu_translate_model_(lnv_context_allocator(ctx), model, ui, "App", &plan));
    it_global = amb_find_in_level_(plan.top_menus, plan.top_count, "Global Dup");
    it_editor = amb_find_in_level_(plan.top_menus, plan.top_count, "Editor Dup");
    LNV_REQUIRE(it_global != NULL && it_editor != NULL);
    LNV_CHECK(it_global->enabled && it_editor->enabled);
    LNV_CHECK_EQ_U64(it_global->shortcut.key, (uint64_t)LNV_KEY_UNKNOWN);
    LNV_CHECK_EQ_U64(it_editor->shortcut.key, (uint64_t)'d');

    lnv_app_menu_plan_destroy_(&plan);
    lnv_menu_model_destroy(model);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* KI-1284 case 2: disabled/out-of-scope item never steals shortcut from active item;
 * when no command owns the key, the first disabled/out-of-scope item keeps it grayed out. */
static void test_app_menu_ki1284_shortcut_disabled_does_not_steal(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode pa = {0u}, pb = {0u}, other = {0u};
    LnvCommand ca = {0u}, coff = {0u}, cb = {0u};
    LnvCommandDesc cd;
    LnvMenuModel *model = NULL;
    LnvMenuModelItem items[3], top;
    LnvAppMenuPlan_ plan;
    const LnvAppMenuItem *ia, *ioff, *ib;

    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_CHECK_OK(lnv_ui_create(ctx, NULL, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &pa));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &pb));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &other));
    LNV_CHECK_OK(lnv_node_set_bool(ui, pa, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_set_bool(ui, pb, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_set_bool(ui, other, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), pa));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), pb));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), other));

    cd = lnv_command_desc_default(); cd.execute = amb_noop_;
    cd.name = "pa.dup"; cd.label = "Panel A Dup"; cd.scope = pa;
    cd.shortcut.key = (LnvKey)'d'; cd.shortcut.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &ca));

    cd = lnv_command_desc_default(); cd.execute = amb_noop_;
    cd.name = "global.off"; cd.label = "Global Off";
    cd.shortcut.key = (LnvKey)'d'; cd.shortcut.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &coff));
    lnv_ui_command_set_enabled(ui, coff, false);

    cd = lnv_command_desc_default(); cd.execute = amb_noop_;
    cd.name = "pb.dup"; cd.label = "Panel B Dup"; cd.scope = pb;
    cd.shortcut.key = (LnvKey)'d'; cd.shortcut.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &cb));

    memset(items, 0, sizeof(items));
    items[0].kind = LNV_MENU_MODEL_COMMAND; items[0].command_name = "pa.dup";
    items[1].kind = LNV_MENU_MODEL_COMMAND; items[1].command_name = "global.off";
    items[2].kind = LNV_MENU_MODEL_COMMAND; items[2].command_name = "pb.dup";
    memset(&top, 0, sizeof(top));
    top.kind = LNV_MENU_MODEL_SUBMENU; top.label_utf8 = "Edit"; top.children = items; top.child_count = 3u;
    LNV_CHECK_OK(lnv_menu_model_create(ctx, &top, 1u, &model));

    /* Focus on pb: pb.dup is active -> gets 'd'; earlier disabled/out-of-scope items must NOT steal it. */
    LNV_CHECK_OK(lnv_node_focus(ui, pb, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_app_menu_translate_model_(lnv_context_allocator(ctx), model, ui, "App", &plan));
    ia = amb_find_in_level_(plan.top_menus, plan.top_count, "Panel A Dup");
    ioff = amb_find_in_level_(plan.top_menus, plan.top_count, "Global Off");
    ib = amb_find_in_level_(plan.top_menus, plan.top_count, "Panel B Dup");
    LNV_REQUIRE(ia != NULL && ioff != NULL && ib != NULL);
    LNV_CHECK(!ia->enabled && !ioff->enabled && ib->enabled);
    LNV_CHECK_EQ_U64(ia->shortcut.key, (uint64_t)LNV_KEY_UNKNOWN);
    LNV_CHECK_EQ_U64(ioff->shortcut.key, (uint64_t)LNV_KEY_UNKNOWN);
    LNV_CHECK_EQ_U64(ib->shortcut.key, (uint64_t)'d');
    lnv_app_menu_plan_destroy_(&plan);

    /* Focus on other: no enabled command owns 'd' -> first inactive item (Panel A Dup) keeps gray 'd'. */
    LNV_CHECK_OK(lnv_node_focus(ui, other, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_app_menu_translate_model_(lnv_context_allocator(ctx), model, ui, "App", &plan));
    ia = amb_find_in_level_(plan.top_menus, plan.top_count, "Panel A Dup");
    ioff = amb_find_in_level_(plan.top_menus, plan.top_count, "Global Off");
    ib = amb_find_in_level_(plan.top_menus, plan.top_count, "Panel B Dup");
    LNV_REQUIRE(ia != NULL && ioff != NULL && ib != NULL);
    LNV_CHECK(!ia->enabled && !ioff->enabled && !ib->enabled);
    LNV_CHECK_EQ_U64(ia->shortcut.key, (uint64_t)'d');
    LNV_CHECK_EQ_U64(ioff->shortcut.key, (uint64_t)LNV_KEY_UNKNOWN);
    LNV_CHECK_EQ_U64(ib->shortcut.key, (uint64_t)LNV_KEY_UNKNOWN);
    lnv_app_menu_plan_destroy_(&plan);

    lnv_menu_model_destroy(model);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* KI-1284 case 3: two-chord prefix blocks single-stroke shortcut on native menu item. */
static void test_app_menu_ki1284_shortcut_chord_prefix_blocks_single(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvCommand c_single = {0u}, c_chord = {0u};
    LnvCommandDesc cd;
    LnvMenuModel *model = NULL;
    LnvMenuModelItem item, top;
    LnvAppMenuPlan_ plan;
    const LnvAppMenuItem *it;

    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_CHECK_OK(lnv_ui_create(ctx, NULL, &ui));

    cd = lnv_command_desc_default(); cd.execute = amb_noop_;
    cd.name = "edit.single_k"; cd.label = "Single K";
    cd.shortcut.key = (LnvKey)'k'; cd.shortcut.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_single));

    cd = lnv_command_desc_default(); cd.execute = amb_noop_;
    cd.name = "edit.chord_kc"; cd.label = "Chord KC";
    cd.shortcut.key = (LnvKey)'k'; cd.shortcut.mods = LNV_MOD_PRIMARY;
    cd.shortcut_second.key = (LnvKey)'c'; cd.shortcut_second.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_chord));

    memset(&item, 0, sizeof(item));
    item.kind = LNV_MENU_MODEL_COMMAND; item.command_name = "edit.single_k";
    memset(&top, 0, sizeof(top));
    top.kind = LNV_MENU_MODEL_SUBMENU; top.label_utf8 = "Edit"; top.children = &item; top.child_count = 1u;
    LNV_CHECK_OK(lnv_menu_model_create(ctx, &top, 1u, &model));

    LNV_CHECK_OK(lnv_app_menu_translate_model_(lnv_context_allocator(ctx), model, ui, "App", &plan));
    it = amb_find_in_level_(plan.top_menus, plan.top_count, "Single K");
    LNV_REQUIRE(it != NULL);
    LNV_CHECK(it->enabled);
    LNV_CHECK_EQ_U64(it->shortcut.key, (uint64_t)LNV_KEY_UNKNOWN);
    lnv_app_menu_plan_destroy_(&plan);

    /* Disabling the chord command restores Single K's shortcut. */
    lnv_ui_command_set_enabled(ui, c_chord, false);
    LNV_CHECK_OK(lnv_app_menu_translate_model_(lnv_context_allocator(ctx), model, ui, "App", &plan));
    it = amb_find_in_level_(plan.top_menus, plan.top_count, "Single K");
    LNV_REQUIRE(it != NULL);
    LNV_CHECK_EQ_U64(it->shortcut.key, (uint64_t)'k');
    lnv_app_menu_plan_destroy_(&plan);

    lnv_menu_model_destroy(model);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* A menu of macOS cannot show a shortcut of two strokes. Quit then keeps the one that everybody expects, unless that key does
 * something else. */
static void test_app_menu_quit_with_two_strokes(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvCommand quit = {0u}, other = {0u};
    LnvCommandDesc cd;
    LnvMenuModel *model = NULL;
    LnvMenuModelItem item, top;
    LnvAppMenuPlan_ plan;
    const LnvAppMenuItem *it;

    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_CHECK_OK(lnv_ui_create(ctx, NULL, &ui));
    cd = lnv_command_desc_default(); cd.execute = amb_noop_;
    cd.name = "app.quit"; cd.label = "Leave";
    cd.shortcut.key = (LnvKey)'k'; cd.shortcut.mods = LNV_MOD_PRIMARY;
    cd.shortcut_second.key = (LnvKey)'q'; cd.shortcut_second.mods = LNV_MOD_PRIMARY;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &quit));

    memset(&item, 0, sizeof(item));
    item.kind = LNV_MENU_MODEL_COMMAND; item.command_name = "app.quit"; item.role = LNV_APP_MENU_ROLE_QUIT;
    memset(&top, 0, sizeof(top));
    top.kind = LNV_MENU_MODEL_SUBMENU; top.label_utf8 = "File"; top.children = &item; top.child_count = 1u;
    LNV_CHECK_OK(lnv_menu_model_create(ctx, &top, 1u, &model));

    LNV_CHECK_OK(lnv_app_menu_translate_model_(lnv_context_allocator(ctx), model, ui, "App", &plan));
    it = amb_find_in_level_(plan.top_menus, plan.top_count, "Leave");
    LNV_REQUIRE(it != NULL);
    LNV_CHECK_EQ_U64(it->shortcut.key, (uint64_t)'q');
    LNV_CHECK_EQ_U64(it->shortcut.mods, (uint64_t)LNV_MOD_SUPER);
    lnv_app_menu_plan_destroy_(&plan);

    cd = lnv_command_desc_default(); cd.execute = amb_noop_;
    cd.name = "edit.quote"; cd.label = "Quote";
    cd.shortcut.key = (LnvKey)'q'; cd.shortcut.mods = LNV_MOD_SUPER;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &other));
    LNV_CHECK_OK(lnv_app_menu_translate_model_(lnv_context_allocator(ctx), model, ui, "App", &plan));
    it = amb_find_in_level_(plan.top_menus, plan.top_count, "Leave");
    LNV_REQUIRE(it != NULL);
    LNV_CHECK_EQ_U64(it->shortcut.key, (uint64_t)LNV_KEY_UNKNOWN);
    lnv_app_menu_plan_destroy_(&plan);

    lnv_menu_model_destroy(model);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(app_menu) = {
    {"app.menu.role_alignment", test_app_menu_role_alignment},
    {"app.menu.macos_auto_relocation_and_shortcuts", test_app_menu_macos_auto_relocation_and_shortcuts},
    {"app.menu.macos_custom_app_menu_preserved", test_app_menu_macos_custom_app_menu_preserved},
    {"app.menu.macos_app_name", test_app_menu_macos_app_name},
    {"app.menu.macos_edit_items", test_app_menu_macos_edit_items},
    {"app.menu.ki1284_shortcut_inner_scope_wins", test_app_menu_ki1284_shortcut_inner_scope_wins},
    {"app.menu.ki1284_shortcut_disabled_does_not_steal", test_app_menu_ki1284_shortcut_disabled_does_not_steal},
    {"app.menu.ki1284_shortcut_chord_prefix_blocks_single", test_app_menu_ki1284_shortcut_chord_prefix_blocks_single},
    {"app.menu.quit_with_two_strokes", test_app_menu_quit_with_two_strokes},
};
LNV_TEST_SUITE_COUNT(app_menu);
