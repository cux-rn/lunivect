/*
 * Lunivect UI - Phase 3 Menu, MenuItem, MenuSeparator, Dialog, and TabView tests (T3-UI-04, RFC-0014).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/text.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"
#include "../unit/test_synth_font.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ==== Counting Allocator ===================================================================== */

typedef struct WoCountAlloc {
    uint64_t alloc_count;
    uint64_t realloc_count;
    uint64_t free_count;
    uint64_t live_bytes;
} WoCountAlloc;

static void *wo_alloc(void *user, size_t size, size_t align)
{
    WoCountAlloc *ca = (WoCountAlloc *)user;
    void *p;
    (void)align;
    p = malloc(size > 0u ? size : 1u);
    if (p != NULL) {
        ca->alloc_count++;
        ca->live_bytes += (uint64_t)size;
    }
    return p;
}

static void *wo_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    WoCountAlloc *ca = (WoCountAlloc *)user;
    void *p;
    (void)align;
    p = realloc(ptr, new_size > 0u ? new_size : 1u);
    if (p != NULL) {
        ca->realloc_count++;
        ca->live_bytes = ca->live_bytes - (uint64_t)old_size + (uint64_t)new_size;
    }
    return p;
}

static void wo_free(void *user, void *ptr, size_t size, size_t align)
{
    WoCountAlloc *ca = (WoCountAlloc *)user;
    (void)align;
    if (ptr != NULL) {
        ca->free_count++;
        ca->live_bytes -= (uint64_t)size;
        free(ptr);
    }
}

/* ==== Helpers ================================================================================ */

static void wo_step(LnvUi *ui, float w, float h, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static LnvEvent wo_key_ev(LnvKey key, LnvKeyMods mods, int64_t t_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = t_ns;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    return ev;
}

static LnvEvent wo_ptr_ev(uint32_t type, uint32_t button, float x, float y, int64_t t_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = t_ns;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = button;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    return ev;
}

static void wo_click(LnvUi *ui, float x, float y, float w, float h, int64_t *t_ns)
{
    LnvEvent ev = wo_ptr_ev(LNV_EVENT_POINTER_MOVE, 0u, x, y, *t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, w, h, *t_ns);
    *t_ns += 16000000LL;
    ev = wo_ptr_ev(LNV_EVENT_POINTER_DOWN, LNV_BUTTON_LEFT, x, y, *t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, w, h, *t_ns);
    *t_ns += 16000000LL;
    ev = wo_ptr_ev(LNV_EVENT_POINTER_UP, LNV_BUTTON_LEFT, x, y, *t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, w, h, *t_ns);
    *t_ns += 16000000LL;
}

static bool wo_sem_subtree_contains(const LnvUi *ui, LnvNode cur, LnvNode target)
{
    LnvNode children[32];
    uint32_t cnt, i;
    if (lnv_node_eq(cur, target)) return true;
    cnt = lnv_ui_semantic_children(ui, cur, children, 32u);
    if (cnt > 32u) cnt = 32u;
    for (i = 0u; i < cnt; ++i) {
        if (wo_sem_subtree_contains(ui, children[i], target)) return true;
    }
    return false;
}

typedef struct WoMenuLog {
    uint32_t cmd_execs;
    uint32_t item_clicks;
    uint32_t popup_closes;
} WoMenuLog;

static void wo_cmd_cb(LnvUi *ui, LnvCommand cmd, void *user)
{
    WoMenuLog *log = (WoMenuLog *)user;
    (void)ui;
    (void)cmd;
    log->cmd_execs++;
}

static void wo_click_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WoMenuLog *log = (WoMenuLog *)user;
    (void)ui;
    (void)ev;
    log->item_clicks++;
}

static void wo_popup_close_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WoMenuLog *log = (WoMenuLog *)user;
    (void)ui;
    (void)ev;
    log->popup_closes++;
}

/* ==== 1. Menu / MenuItem / MenuSeparator ===================================================== */

static void test_menu_cascade_hover_cycle_command_and_semantics(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, col, btn, menu, item_cmd, sep, item_chk, item_sub, sub_menu, sub_item, cycle_item;
    LnvCommand cmd = {0u};
    LnvCommandDesc cd;
    WoMenuLog log;
    LnvEvent ev;
    LnvRect rb;
    LnvSemantics sem;
    LnvValue v;
    int64_t t_ns = 10000000LL;

    memset(&log, 0, sizeof(log));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn));
    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_TEXT, "Open Menu"));
    LNV_CHECK_OK(lnv_node_append(ui, col, btn));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));

    /* Register command with label + shortcut. */
    memset(&cd, 0, sizeof(cd));
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "edit.save";
    cd.label = "Save Track";
    cd.shortcut.key = (LnvKey)'s';
    cd.shortcut.mods = LNV_MOD_CTRL;
    cd.execute = wo_cmd_cb;
    cd.user = &log;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &cmd));

    /* Build detached Menu + cascading Submenu. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU, &menu));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &item_cmd));
    v.type = LNV_VALUE_COMMAND;
    v.u.command = cmd;
    LNV_CHECK_OK(lnv_node_set(ui, item_cmd, LNV_PROP_COMMAND, &v));
    LNV_CHECK_OK(lnv_node_on(ui, item_cmd, LNV_UI_EVENT_CLICK, 0u, wo_click_cb, &log, NULL));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_SEPARATOR, &sep));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &item_chk));
    LNV_CHECK_OK(lnv_node_set_string(ui, item_chk, LNV_PROP_TEXT, "Loop"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, item_chk, LNV_PROP_CHECKABLE, true));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU, &sub_menu));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &sub_item));
    LNV_CHECK_OK(lnv_node_set_string(ui, sub_item, LNV_PROP_TEXT, "FLAC 24-bit"));
    LNV_CHECK_OK(lnv_node_on(ui, sub_item, LNV_UI_EVENT_CLICK, 0u, wo_click_cb, &log, NULL));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &cycle_item));
    LNV_CHECK_OK(lnv_node_set_string(ui, cycle_item, LNV_PROP_TEXT, "Cycle Back"));
    v.type = LNV_VALUE_NODE;
    v.u.node = menu; /* intentionally forms cycle back to root menu */
    LNV_CHECK_OK(lnv_node_set(ui, cycle_item, LNV_PROP_SUBMENU, &v));
    LNV_CHECK_OK(lnv_node_append(ui, sub_menu, sub_item));
    LNV_CHECK_OK(lnv_node_append(ui, sub_menu, cycle_item));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &item_sub));
    LNV_CHECK_OK(lnv_node_set_string(ui, item_sub, LNV_PROP_TEXT, "Export"));
    v.type = LNV_VALUE_NODE;
    v.u.node = sub_menu;
    LNV_CHECK_OK(lnv_node_set(ui, item_sub, LNV_PROP_SUBMENU, &v));

    LNV_CHECK_OK(lnv_node_append(ui, menu, item_cmd));
    LNV_CHECK_OK(lnv_node_append(ui, menu, sep));
    LNV_CHECK_OK(lnv_node_append(ui, menu, item_chk));
    LNV_CHECK_OK(lnv_node_append(ui, menu, item_sub));
    LNV_CHECK_OK(lnv_node_on(ui, menu, LNV_UI_EVENT_POPUP_CLOSED, 0u, wo_popup_close_cb, &log, NULL));

    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;

    /* Invalid open checks. */
    LNV_CHECK_EQ_INT(lnv_menu_open(ui, btn, btn, LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_menu_open_context(ui, menu, btn, lnv_vec2(NAN, 10.0f)), LNV_ERR_INVALID_ARGUMENT);

    /* Focus button, then open menu below it. */
    LNV_CHECK_OK(lnv_node_focus(ui, btn, LNV_FOCUS_TAB));
    LNV_CHECK_OK(lnv_menu_open(ui, menu, btn, LNV_POPUP_BELOW, lnv_vec2(0.0f, 2.0f)));
    /* Already open rejected with PRECONDITION. */
    LNV_CHECK_EQ_INT(lnv_menu_open(ui, menu, btn, LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)), LNV_ERR_PRECONDITION);
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;

    /* Semantics: item_cmd falls back to command label "Save Track" & has CLICK action. */
    LNV_CHECK_OK(lnv_ui_semantics(ui, item_cmd, &sem));
    LNV_CHECK_EQ_U64(sem.role, LNV_ROLE_MENU_ITEM);
    LNV_CHECK(sem.name != NULL && strcmp(sem.name, "Save Track") == 0);
    LNV_CHECK((sem.actions & LNV_SEM_ACTION_CLICK) != 0u);

    /* Disabled command disables item_cmd in semantics. */
    lnv_ui_command_set_enabled(ui, cmd, false);
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_semantics(ui, item_cmd, &sem));
    LNV_CHECK((sem.states & LNV_SEM_STATE_DISABLED) != 0u);

    /* Re-enable command and apply on next update before navigating into item_cmd (RFC-0011 §7.4). */
    lnv_ui_command_set_enabled(ui, cmd, true);
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_node_focus(ui, item_cmd, LNV_FOCUS_ARROW));
    ev = wo_key_ev(LNV_KEY_DOWN, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), item_chk));

    ev = wo_key_ev(LNV_KEY_DOWN, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), item_sub));

    ev = wo_key_ev(LNV_KEY_RIGHT, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), sub_item));

    /* Cycle detection: navigating to cycle_item and pressing Right does NOT crash or re-open root menu. */
    ev = wo_key_ev(LNV_KEY_DOWN, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), cycle_item));
    ev = wo_key_ev(LNV_KEY_RIGHT, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), cycle_item));

    /* Left closes sub_menu and restores focus to item_sub. */
    ev = wo_key_ev(LNV_KEY_LEFT, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), item_sub));

    /* 150 ms hover timer on item_sub opens sub_menu automatically. */
    rb = lnv_node_window_bounds(ui, item_sub);
    ev = wo_ptr_ev(LNV_EVENT_POINTER_MOVE, 0u, rb.x + rb.w * 0.5f, rb.y + rb.h * 0.5f, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 160000000LL;
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_node_bounds(ui, sub_menu).w > 0.0f);

    /* Escape closes sub_menu first (focus back to item_sub), then Escape closes root menu (focus back to btn). */
    ev = wo_key_ev(LNV_KEY_ESCAPE, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), item_sub));

    ev = wo_key_ev(LNV_KEY_ESCAPE, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), btn));
    LNV_CHECK_EQ_U64(log.popup_closes, 1u);

    /* Context menu open + semantic CLICK on item_cmd executes command & closes menu & restores focus. */
    LNV_CHECK_OK(lnv_menu_open_context(ui, menu, btn, lnv_vec2(120.0f, 120.0f)));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_semantic_action(ui, item_cmd, LNV_SEM_ACTION_CLICK, NULL));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK_EQ_U64(log.cmd_execs, 1u);
    LNV_CHECK_EQ_U64(log.item_clicks, 1u);
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), btn));

    /* Checkable item toggles checked state on click and closes menu. */
    LNV_CHECK_OK(lnv_menu_open_context(ui, menu, btn, lnv_vec2(120.0f, 120.0f)));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    rb = lnv_node_window_bounds(ui, item_chk);
    wo_click(ui, rb.x + rb.w * 0.5f, rb.y + rb.h * 0.5f, 800.0f, 600.0f, &t_ns);
    LNV_CHECK_OK(lnv_node_get(ui, item_chk, LNV_PROP_CHECKED, &v));
    LNV_CHECK(v.type == LNV_VALUE_BOOL && v.u.b);

    /* Non-owning submenu: destroying parent Menu closes open submenu popup but keeps sub_menu alive! (RFC-0014 §5.2) */
    LNV_CHECK_OK(lnv_menu_open_context(ui, menu, btn, lnv_vec2(100.0f, 100.0f)));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_node_focus(ui, item_sub, LNV_FOCUS_ARROW));
    ev = wo_key_ev(LNV_KEY_RIGHT, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    lnv_node_destroy(ui, menu);
    LNV_CHECK(!lnv_node_is_valid(ui, menu));
    LNV_CHECK(lnv_node_is_valid(ui, sub_menu));
    LNV_CHECK(lnv_node_is_valid(ui, sub_item));

    lnv_node_destroy(ui, sub_menu);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 2. Dialog ============================================================================== */

typedef struct WoDialogLog {
    uint32_t close_count;
    int32_t last_result;
    LnvPopupCloseReason last_reason;
    uint32_t bg_clicks;
} WoDialogLog;

static void wo_dlg_close_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WoDialogLog *log = (WoDialogLog *)user;
    const LnvDialogCloseEventArgs *a = (const LnvDialogCloseEventArgs *)ev->args;
    (void)ui;
    log->close_count++;
    if (a != NULL) {
        log->last_result = a->result;
        log->last_reason = a->reason;
    }
}

static void wo_bg_click_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WoDialogLog *log = (WoDialogLog *)user;
    (void)ui;
    (void)ev;
    log->bg_clicks++;
}

static void test_dialog_modal_dismissible_close_nested_and_inheritance(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, col, anchor_box, bg_btn, dlg1, body1, ok1, cancel1, dlg2, ok2;
    WoDialogLog log;
    LnvEvent ev;
    LnvRect db, br;
    LnvSemantics sem;
    LnvValue v;
    int64_t t_ns = 10000000LL;

    memset(&log, 0, sizeof(log));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &bg_btn));
    LNV_CHECK_OK(lnv_node_set_string(ui, bg_btn, LNV_PROP_TEXT, "Background"));
    LNV_CHECK_OK(lnv_node_set_length(ui, bg_btn, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, bg_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_on(ui, bg_btn, LNV_UI_EVENT_CLICK, 0u, wo_bg_click_cb, &log, NULL));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &anchor_box));
    LNV_CHECK_OK(lnv_node_set_enum(ui, anchor_box, LNV_PROP_DIRECTION, 2u)); /* RTL */
    LNV_CHECK_OK(lnv_node_set_float(ui, anchor_box, LNV_PROP_FONT_SIZE, 19.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, bg_btn));
    LNV_CHECK_OK(lnv_node_append(ui, col, anchor_box));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));

    /* Detached Dialog 1 */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_DIALOG, &dlg1));
    LNV_CHECK_OK(lnv_node_set_string(ui, dlg1, LNV_PROP_TITLE, "Confirm Delete"));
    LNV_CHECK_OK(lnv_node_set_length(ui, dlg1, LNV_PROP_WIDTH, lnv_length_dp(320.0f)));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ROW, &body1));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &ok1));
    LNV_CHECK_OK(lnv_node_set_string(ui, ok1, LNV_PROP_TEXT, "OK"));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &cancel1));
    LNV_CHECK_OK(lnv_node_set_string(ui, cancel1, LNV_PROP_TEXT, "Cancel"));
    LNV_CHECK_OK(lnv_node_append(ui, body1, ok1));
    LNV_CHECK_OK(lnv_node_append(ui, body1, cancel1));
    LNV_CHECK_OK(lnv_node_append(ui, dlg1, body1));
    LNV_CHECK_OK(lnv_node_on(ui, dlg1, LNV_UI_EVENT_CLOSE, 0u, wo_dlg_close_cb, &log, NULL));

    /* Detached Dialog 2 (nested) */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_DIALOG, &dlg2));
    LNV_CHECK_OK(lnv_node_set_string(ui, dlg2, LNV_PROP_TITLE, "Second Dialog"));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &ok2));
    LNV_CHECK_OK(lnv_node_set_string(ui, ok2, LNV_PROP_TEXT, "Done"));
    LNV_CHECK_OK(lnv_node_append(ui, dlg2, ok2));
    LNV_CHECK_OK(lnv_node_on(ui, dlg2, LNV_UI_EVENT_CLOSE, 0u, wo_dlg_close_cb, &log, NULL));

    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;

    /* Invalid open checks. */
    LNV_CHECK_EQ_INT(lnv_dialog_open(ui, bg_btn, anchor_box), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(!lnv_dialog_is_open(ui, dlg1));

    /* Open modal + dismissible Dialog 1 anchored to RTL/19dp anchor_box. */
    LNV_CHECK_OK(lnv_node_focus(ui, bg_btn, LNV_FOCUS_TAB));
    LNV_CHECK_OK(lnv_dialog_open(ui, dlg1, anchor_box));
    LNV_CHECK(lnv_dialog_is_open(ui, dlg1));
    LNV_CHECK_EQ_INT(lnv_dialog_open(ui, dlg1, anchor_box), LNV_ERR_PRECONDITION);
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;

    /* Viewport centered despite anchor, while inheriting fontSize=19 and RTL from anchor_box! */
    db = lnv_node_window_bounds(ui, dlg1);
    LNV_CHECK_NEAR(db.x + db.w * 0.5f, 400.0f, 2.0f);
    LNV_CHECK_NEAR(db.y + db.h * 0.5f, 300.0f, 2.0f);
    LNV_CHECK_OK(lnv_node_get(ui, dlg1, LNV_PROP_FONT_SIZE, &v));
    LNV_CHECK_NEAR(v.u.f, 19.0f, 1e-3f);
    LNV_CHECK_OK(lnv_node_get(ui, dlg1, LNV_PROP_DIRECTION, &v));
    LNV_CHECK_EQ_U64(v.u.bits, 2u);

    /* Semantics: LNV_ROLE_DIALOG with nameFrom title. */
    LNV_CHECK_OK(lnv_ui_semantics(ui, dlg1, &sem));
    LNV_CHECK_EQ_U64(sem.role, LNV_ROLE_DIALOG);
    LNV_CHECK(sem.name != NULL && strcmp(sem.name, "Confirm Delete") == 0);

    /* Focus moved to first focusable descendant (ok1), Tab traps inside dlg1. */
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), ok1));
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), cancel1));
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), ok1));

    /* Clicking backdrop over bg_btn dismisses dlg1 with CANCEL/OUTSIDE AND does NOT click bg_btn underneath! */
    br = lnv_node_window_bounds(ui, bg_btn);
    wo_click(ui, br.x + 10.0f, br.y + 10.0f, 800.0f, 600.0f, &t_ns);
    LNV_CHECK(!lnv_dialog_is_open(ui, dlg1));
    LNV_CHECK_EQ_U64(log.close_count, 1u);
    LNV_CHECK_EQ_INT(log.last_result, LNV_DIALOG_RESULT_CANCEL);
    LNV_CHECK_EQ_U64(log.last_reason, LNV_POPUP_CLOSE_OUTSIDE);
    LNV_CHECK_EQ_U64(log.bg_clicks, 0u);
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), bg_btn));

    /* Non-dismissible modal dialog ignores Escape and backdrop clicks, closes via programmatic lnv_dialog_close. */
    LNV_CHECK_OK(lnv_node_set_bool(ui, dlg1, LNV_PROP_DISMISSIBLE, false));
    LNV_CHECK_OK(lnv_dialog_open(ui, dlg1, anchor_box));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    ev = wo_key_ev(LNV_KEY_ESCAPE, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_dialog_is_open(ui, dlg1));
    wo_click(ui, br.x + 10.0f, br.y + 10.0f, 800.0f, 600.0f, &t_ns);
    LNV_CHECK(lnv_dialog_is_open(ui, dlg1));
    LNV_CHECK_EQ_U64(log.bg_clicks, 0u);

    /* Nested dialog LIFO focus restore + custom user result code. */
    LNV_CHECK_OK(lnv_dialog_open(ui, dlg2, dlg1));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), ok2));
    lnv_dialog_close(ui, dlg2, 107);
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(!lnv_dialog_is_open(ui, dlg2));
    LNV_CHECK_EQ_U64(log.close_count, 2u);
    LNV_CHECK_EQ_INT(log.last_result, 107);
    LNV_CHECK_EQ_U64(log.last_reason, LNV_POPUP_CLOSE_PROGRAM);
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), ok1));

    /* Close dlg1 with ACCEPT -> restores focus to bg_btn. */
    lnv_dialog_close(ui, dlg1, LNV_DIALOG_RESULT_ACCEPT);
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(!lnv_dialog_is_open(ui, dlg1));
    LNV_CHECK_EQ_U64(log.close_count, 3u);
    LNV_CHECK_EQ_INT(log.last_result, LNV_DIALOG_RESULT_ACCEPT);
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), bg_btn));

    /* Non-modal dismissible dialog (PR #110 review):
     * 1) clicking lower bg_btn works normally;
     * 2) clicking lower bg_btn does NOT dismiss the non-modal dialog (and Esc while focus is outside does not close);
     * 3) Esc while focus is inside the non-modal dialog closes it with CANCEL + LNV_POPUP_CLOSE_ESCAPE. */
    LNV_CHECK_OK(lnv_node_set_bool(ui, dlg2, LNV_PROP_MODAL, false));
    LNV_CHECK_OK(lnv_node_set_bool(ui, dlg2, LNV_PROP_DISMISSIBLE, true));
    LNV_CHECK_OK(lnv_dialog_open(ui, dlg2, anchor_box));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_dialog_is_open(ui, dlg2));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), ok2));

    /* Click lower bg_btn -> click fires (bg_clicks == 1), focus moves to bg_btn, dlg2 stays open! */
    wo_click(ui, br.x + 10.0f, br.y + 10.0f, 800.0f, 600.0f, &t_ns);
    LNV_CHECK_EQ_U64(log.bg_clicks, 1u);
    LNV_CHECK(lnv_dialog_is_open(ui, dlg2));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), bg_btn));

    /* Escape while focus is on bg_btn (outside non-modal dlg2) does NOT close dlg2. */
    ev = wo_key_ev(LNV_KEY_ESCAPE, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_dialog_is_open(ui, dlg2));

    /* Move focus back inside dlg2 (ok2) and press Escape -> closes dlg2 with CANCEL + ESCAPE! */
    LNV_CHECK_OK(lnv_node_focus(ui, ok2, LNV_FOCUS_PROGRAM));
    ev = wo_key_ev(LNV_KEY_ESCAPE, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 800.0f, 600.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(!lnv_dialog_is_open(ui, dlg2));
    LNV_CHECK_EQ_U64(log.close_count, 4u);
    LNV_CHECK_EQ_INT(log.last_result, LNV_DIALOG_RESULT_CANCEL);
    LNV_CHECK_EQ_U64(log.last_reason, LNV_POPUP_CLOSE_ESCAPE);

    lnv_node_destroy(ui, dlg2);
    lnv_node_destroy(ui, dlg1);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 3. TabView ============================================================================= */

typedef struct WoTabLog {
    uint32_t change_count;
    int32_t last_old;
    int32_t last_new;
    uint32_t close_req_count;
    int32_t last_close_idx;
    LnvNode last_close_page;
} WoTabLog;

static void wo_tab_change_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WoTabLog *log = (WoTabLog *)user;
    const LnvTabChangeEventArgs *a = (const LnvTabChangeEventArgs *)ev->args;
    (void)ui;
    log->change_count++;
    if (a != NULL) {
        log->last_old = a->old_index;
        log->last_new = a->new_index;
    }
}

static void wo_tab_close_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WoTabLog *log = (WoTabLog *)user;
    const LnvTabCloseEventArgs *a = (const LnvTabCloseEventArgs *)ev->args;
    (void)ui;
    log->close_req_count++;
    if (a != NULL) {
        log->last_close_idx = a->index;
        log->last_close_page = a->page;
    }
}

static void test_tab_view_state_visibility_close_semantics_and_overflow(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, col, tv, p0, p1, p2, p3, tf0, btn2;
    WoTabLog log;
    LnvEvent ev;
    LnvValue v;
    LnvSemantics sem;
    LnvRect b0;
    int64_t t_ns = 10000000LL;

    memset(&log, 0, sizeof(log));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TAB_VIEW, &tv));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_WIDTH, lnv_length_dp(420.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(260.0f)));
    LNV_CHECK_OK(lnv_node_on(ui, tv, LNV_UI_EVENT_TAB_CHANGE, 0u, wo_tab_change_cb, &log, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, tv, LNV_UI_EVENT_TAB_CLOSE_REQUESTED, 0u, wo_tab_close_cb, &log, NULL));

    /* Page 0 with TextField (state must be preserved while inactive). */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &p0));
    LNV_CHECK_OK(lnv_node_set_string(ui, p0, LNV_PROP_TAB_VIEW_TITLE, "Playlist"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, p0, LNV_PROP_TAB_VIEW_CLOSABLE, true));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf0));
    LNV_CHECK_OK(lnv_node_set_string(ui, tf0, LNV_PROP_TEXT, "KeepMe"));
    LNV_CHECK_OK(lnv_node_append(ui, p0, tf0));

    /* Page 1: disabled tab (must be skipped by keyboard, Ctrl+Tab, and SEM SET_VALUE). */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &p1));
    LNV_CHECK_OK(lnv_node_set_string(ui, p1, LNV_PROP_TAB_VIEW_TITLE, "Locked"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, p1, LNV_PROP_TAB_VIEW_DISABLED, true));

    /* Page 2 with Button. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &p2));
    LNV_CHECK_OK(lnv_node_set_string(ui, p2, LNV_PROP_TAB_VIEW_TITLE, "Equalizer"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, p2, LNV_PROP_TAB_VIEW_CLOSABLE, true));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn2));
    LNV_CHECK_OK(lnv_node_set_string(ui, btn2, LNV_PROP_TEXT, "Reset EQ"));
    LNV_CHECK_OK(lnv_node_append(ui, p2, btn2));

    /* Page 3. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &p3));
    LNV_CHECK_OK(lnv_node_set_string(ui, p3, LNV_PROP_TAB_VIEW_TITLE, "Spectrum"));

    LNV_CHECK_OK(lnv_node_append(ui, tv, p0));
    LNV_CHECK_OK(lnv_node_append(ui, tv, p1));
    LNV_CHECK_OK(lnv_node_append(ui, tv, p2));
    LNV_CHECK_OK(lnv_node_append(ui, tv, p3));
    LNV_CHECK_OK(lnv_node_append(ui, col, tv));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));

    wo_step(ui, 600.0f, 400.0f, t_ns);
    t_ns += 16000000LL;

    /* Active page 0 is in semantics & hit-test; inactive pages 1, 2, 3 are hidden from semantics & hit-test. */
    LNV_CHECK_OK(lnv_ui_semantics(ui, tv, &sem));
    LNV_CHECK_EQ_U64(sem.role, LNV_ROLE_TAB_LIST);
    LNV_CHECK_NEAR(sem.value, 0.0f, 1e-3f);
    LNV_CHECK_NEAR(sem.min_value, 0.0f, 1e-3f);
    LNV_CHECK_NEAR(sem.max_value, 3.0f, 1e-3f);
    LNV_CHECK(sem.value_text != NULL && strcmp(sem.value_text, "Playlist") == 0);
    LNV_CHECK((sem.actions & LNV_SEM_ACTION_SET_VALUE) != 0u);
    LNV_CHECK(wo_sem_subtree_contains(ui, tv, tf0));
    LNV_CHECK(!wo_sem_subtree_contains(ui, tv, btn2));

    /* Ctrl+Tab from focused descendant tf0 skips disabled page 1 -> lands on page 2, moving focus out of hidden p0! */
    LNV_CHECK_OK(lnv_node_focus(ui, tf0, LNV_FOCUS_PROGRAM));
    ev = wo_key_ev(LNV_KEY_TAB, LNV_MOD_CTRL, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 600.0f, 400.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK_EQ_U64(log.change_count, 1u);
    LNV_CHECK_EQ_INT(log.last_old, 0);
    LNV_CHECK_EQ_INT(log.last_new, 2);
    LNV_CHECK(!lnv_node_eq(lnv_ui_focused(ui), tf0)); /* focus left hidden page 0 */

    /* Page 2 is now visible & hit-testable; page 0 is hidden from semantics but tf0 keeps "KeepMe"! */
    LNV_CHECK(!wo_sem_subtree_contains(ui, tv, tf0));
    LNV_CHECK(wo_sem_subtree_contains(ui, tv, btn2));
    b0 = lnv_node_window_bounds(ui, btn2);
    LNV_CHECK(lnv_node_eq(lnv_ui_hit_test(ui, lnv_vec2(b0.x + 4.0f, b0.y + 4.0f)), btn2));
    LNV_CHECK_OK(lnv_node_get(ui, tf0, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && strcmp(v.u.str.ptr, "KeepMe") == 0);

    /* Semantic SET_VALUE: disabled tab 1 returns PRECONDITION; float 3.0 selects page 3; int 2 returns to page 2. */
    v.type = LNV_VALUE_INT32;
    v.u.i = 1;
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action(ui, tv, LNV_SEM_ACTION_SET_VALUE, &v), LNV_ERR_PRECONDITION);
    v.type = LNV_VALUE_FLOAT;
    v.u.f = 3.0f;
    LNV_CHECK_OK(lnv_ui_semantic_action(ui, tv, LNV_SEM_ACTION_SET_VALUE, &v));
    wo_step(ui, 600.0f, 400.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK_EQ_INT(log.last_new, 3);
    v.type = LNV_VALUE_INT32;
    v.u.i = 2;
    LNV_CHECK_OK(lnv_ui_semantic_action(ui, tv, LNV_SEM_ACTION_SET_VALUE, &v));
    wo_step(ui, 600.0f, 400.0f, t_ns);
    t_ns += 16000000LL;

    /* Delete on focused TabView requests close on closable tab 2 WITHOUT destroying p2! */
    LNV_CHECK_OK(lnv_node_focus(ui, tv, LNV_FOCUS_TAB));
    ev = wo_key_ev(LNV_KEY_DELETE, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 600.0f, 400.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK_EQ_U64(log.close_req_count, 1u);
    LNV_CHECK_EQ_INT(log.last_close_idx, 2);
    LNV_CHECK(lnv_node_eq(log.last_close_page, p2));
    LNV_CHECK(lnv_node_is_valid(ui, p2));

    /* Removing earlier page p0 shifts selectedIndex 2 -> 1 and emits onTabChange. */
    LNV_CHECK_OK(lnv_node_detach(ui, p0));
    wo_step(ui, 600.0f, 400.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_node_get(ui, tv, LNV_PROP_SELECTED_INDEX, &v));
    LNV_CHECK_EQ_INT(v.u.i, 1); /* p2 is now at index 1 */

    /* Removing active page p2 selects nearest enabled page (p3, now index 1). */
    LNV_CHECK_OK(lnv_node_detach(ui, p2));
    wo_step(ui, 600.0f, 400.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_node_get(ui, tv, LNV_PROP_SELECTED_INDEX, &v));
    LNV_CHECK_EQ_INT(v.u.i, 1);

    /* Switch overflow modes (scroll & shrink) and placements (bottom/start/end) cleanly without error. */
    LNV_CHECK_OK(lnv_node_set_enum(ui, tv, LNV_PROP_TAB_OVERFLOW, 1u));  /* shrink */
    LNV_CHECK_OK(lnv_node_set_enum(ui, tv, LNV_PROP_TAB_PLACEMENT, 2u)); /* start */
    wo_step(ui, 240.0f, 200.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_node_set_enum(ui, tv, LNV_PROP_TAB_OVERFLOW, 0u));  /* scroll */
    LNV_CHECK_OK(lnv_node_set_enum(ui, tv, LNV_PROP_TAB_PLACEMENT, 1u)); /* bottom */
    wo_step(ui, 120.0f, 200.0f, t_ns);

    lnv_node_destroy(ui, p0);
    lnv_node_destroy(ui, p2);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 4. TabView Steady-State Zero-Allocation Tab Switching ================================== */

static void test_tab_view_steady_state_zero_alloc_switch(void)
{
    WoCountAlloc ca;
    LnvAllocator alloc;
    LnvContextDesc cdesc;
    LnvContext *ctx = NULL;
    LnvTextEngine *text = NULL;
    LnvFontCollection *fonts = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, col, tv;
    LnvNode pages[4];
    uint8_t *ttf = NULL;
    size_t ttf_size = 0u;
    int64_t t_ns = 10000000LL;
    int i;
    uint64_t allocs_before, reallocs_before, frees_before;
    const char *titles[4] = {"Library", "Queue", "Equalizer", "Signal Chain"};

    memset(&ca, 0, sizeof(ca));
    alloc = lnv_allocator_init();
    alloc.alloc = wo_alloc;
    alloc.realloc = wo_realloc;
    alloc.free = wo_free;
    alloc.user = &ca;
    memset(&cdesc, 0, sizeof(cdesc));
    cdesc.size = (uint32_t)sizeof(cdesc);
    cdesc.allocator = &alloc;

    LNV_REQUIRE(lnv_context_create(&cdesc, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &text) == LNV_OK);
    ttf = lnv_build_synth_multiscript_ttf("TestSynth", &ttf_size);
    LNV_REQUIRE(ttf != NULL && ttf_size > 0u);
    {
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = ttf;
        src.data_size = ttf_size;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(text, &fcd, &fonts) == LNV_OK);
    }

    ud.text = text;
    ud.fonts = fonts;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TAB_VIEW, &tv));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_WIDTH, lnv_length_dp(600.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(360.0f)));
    for (i = 0; i < 4; ++i) {
        LnvNode txt;
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &pages[i]));
        LNV_CHECK_OK(lnv_node_set_string(ui, pages[i], LNV_PROP_TAB_VIEW_TITLE, titles[i]));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &txt));
        LNV_CHECK_OK(lnv_node_set_string(ui, txt, LNV_PROP_TEXT, titles[i]));
        LNV_CHECK_OK(lnv_node_append(ui, pages[i], txt));
        LNV_CHECK_OK(lnv_node_append(ui, tv, pages[i]));
    }
    LNV_CHECK_OK(lnv_node_append(ui, col, tv));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));

    /* Warm up all 4 pages, TabView focus-visible style set, and event queue once so every cache is populated. */
    LNV_CHECK_OK(lnv_node_focus(ui, tv, LNV_FOCUS_TAB));
    for (i = 0; i < 4; ++i) {
        LnvEvent ev = wo_key_ev(LNV_KEY_TAB, LNV_MOD_CTRL, t_ns);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wo_step(ui, 640.0f, 400.0f, t_ns);
        t_ns += 16000000LL;
    }

    allocs_before = ca.alloc_count;
    reallocs_before = ca.realloc_count;
    frees_before = ca.free_count;

    /* Steady state: 100 tab switches via Ctrl+Tab -> strictly 0 heap allocations / reallocs / frees! */
    for (i = 0; i < 100; ++i) {
        LnvEvent ev = wo_key_ev(LNV_KEY_TAB, LNV_MOD_CTRL, t_ns);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wo_step(ui, 640.0f, 400.0f, t_ns);
        t_ns += 16000000LL;
    }

    LNV_CHECK_EQ_U64(ca.alloc_count - allocs_before, 0u);
    LNV_CHECK_EQ_U64(ca.realloc_count - reallocs_before, 0u);
    LNV_CHECK_EQ_U64(ca.free_count - frees_before, 0u);

    lnv_ui_destroy(ui);
    lnv_font_collection_release(fonts);
    lnv_text_engine_destroy(text);
    free(ttf);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(ca.live_bytes, 0u);
}

/* ---- T5-QA-01 [10#5]: a TabView destroyed while it writes its own selected index ------------- */

typedef struct WoTabKill {
    LnvUi *ui;
    LnvNode tv;
    bool armed;
} WoTabKill;

static void wo_tab_kill_store_cb(void *user, const char *path)
{
    WoTabKill *k = (WoTabKill *)user;
    LNV_UNUSED(path);
    if (k->armed) {
        k->armed = false;
        lnv_node_destroy(k->ui, k->tv);
    }
}

static void test_tab_view_destroyed_by_selected_index_write_back(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvModel *m;
    LnvNode root, tv, pages[2];
    LnvBindingDesc bd;
    LnvValue v;
    WoTabKill kill;
    uint64_t tok = 0u;
    int i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    m = lnv_store_model(st);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TAB_VIEW, &tv));
    for (i = 0; i < 2; ++i) {
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &pages[i]));
        LNV_CHECK_OK(lnv_node_set_string(ui, pages[i], LNV_PROP_TAB_VIEW_TITLE, i == 0 ? "One" : "Two"));
        LNV_CHECK_OK(lnv_node_append(ui, tv, pages[i]));
    }
    LNV_CHECK_OK(lnv_node_append(ui, root, tv));

    /* SELECTED_INDEX is written back to the store; another store subscriber destroys the TabView. */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_INT32;
    v.u.i = 0;
    LNV_CHECK_OK(lnv_store_set(st, "tab.sel", &v));
    bd = lnv_binding_desc_default();
    bd.model = m;
    bd.path = "tab.sel";
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(ui, tv, LNV_PROP_SELECTED_INDEX, &bd, NULL));
    kill.ui = ui;
    kill.tv = tv;
    kill.armed = false;
    LNV_CHECK_OK(m->vtbl->subscribe(m, "tab.sel", wo_tab_kill_store_cb, &kill, &tok));
    wo_step(ui, 640.0f, 400.0f, 10000000LL);

    kill.armed = true;
    v.u.i = 1;
    (void)lnv_ui_semantic_action(ui, tv, LNV_SEM_ACTION_SET_VALUE, &v);
    LNV_CHECK(!kill.armed);
    LNV_CHECK(!lnv_node_is_valid(ui, tv));
    LNV_CHECK(!lnv_node_is_valid(ui, pages[0]));
    wo_step(ui, 640.0f, 400.0f, 20000000LL);
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 0u);

    m->vtbl->unsubscribe(m, tok);
    lnv_ui_destroy(ui);
    lnv_store_destroy(st);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(ui_widgets_overlays) = {
    {"ui.widgets.overlays.menu_cascade_hover_cycle_command_and_semantics",
     test_menu_cascade_hover_cycle_command_and_semantics},
    {"ui.widgets.overlays.dialog_modal_dismissible_close_nested_and_inheritance",
     test_dialog_modal_dismissible_close_nested_and_inheritance},
    {"ui.widgets.overlays.tab_view_state_visibility_close_semantics_and_overflow",
     test_tab_view_state_visibility_close_semantics_and_overflow},
    {"ui.widgets.overlays.tab_view_steady_state_zero_alloc_switch", test_tab_view_steady_state_zero_alloc_switch},
    {"ui.widgets.overlays.tab_view_destroyed_by_selected_index_write_back",
     test_tab_view_destroyed_by_selected_index_write_back},
};
LNV_TEST_SUITE_COUNT(ui_widgets_overlays);
