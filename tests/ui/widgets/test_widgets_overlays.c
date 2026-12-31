/*
 * Lunivect UI - Phase 3 Menu, MenuItem, MenuSeparator, Dialog, and TabView tests (T3-UI-04, RFC-0014).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/text.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"
#include "lunivect/ui_workbench.h"
#include "../unit/test_synth_font.h"

#include <math.h>
#include <stdio.h>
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

static void test_menu_scroll_long_menu_wheel_kb_hover_and_submenu(void)
{
    WoCountAlloc ca;
    LnvAllocator al;
    LnvContextDesc cd;
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, btn, menu, sub_menu;
    LnvNode items[40];
    LnvNode sub_items[40];
    LnvEvent ev;
    LnvRect mb, first_b, last_b, smb, sub_last_b;
    LnvNode hit;
    float y_before, y_after, sub_y0;
    int64_t t_ns = 10000000LL;
    char label[32];
    int i, k;

    memset(&ca, 0, sizeof(ca));
    memset(&al, 0, sizeof(al));
    al.size = (uint32_t)sizeof(al);
    al.alloc = wo_alloc;
    al.realloc = wo_realloc;
    al.free = wo_free;
    al.user = &ca;
    cd = lnv_context_desc_default();
    cd.allocator = &al;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn));
    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_TEXT, "Open Long Menu"));
    LNV_CHECK_OK(lnv_node_append(ui, root, btn));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU, &menu));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU, &sub_menu));
    for (i = 0; i < 40; ++i) {
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &sub_items[i]));
        (void)snprintf(label, sizeof(label), "Sub %02d", i);
        LNV_CHECK_OK(lnv_node_set_string(ui, sub_items[i], LNV_PROP_TEXT, label));
        LNV_CHECK_OK(lnv_node_append(ui, sub_menu, sub_items[i]));
    }
    for (i = 0; i < 40; ++i) {
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &items[i]));
        (void)snprintf(label, sizeof(label), "Item %02d", i);
        LNV_CHECK_OK(lnv_node_set_string(ui, items[i], LNV_PROP_TEXT, label));
        if (i == 0) {
            LnvValue nv;
            memset(&nv, 0, sizeof(nv));
            nv.type = LNV_VALUE_NODE;
            nv.u.node = sub_menu;
            LNV_CHECK_OK(lnv_node_set(ui, items[i], LNV_PROP_SUBMENU, &nv));
        }
        LNV_CHECK_OK(lnv_node_append(ui, menu, items[i]));
    }

    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 16000000LL;

    LNV_CHECK_OK(lnv_menu_open_context(ui, menu, btn, lnv_vec2(100.0f, 100.0f)));
    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 16000000LL;

    mb = lnv_node_window_bounds(ui, menu);
    first_b = lnv_node_window_bounds(ui, items[0]);
    last_b = lnv_node_window_bounds(ui, items[39]);
    LNV_CHECK(mb.y >= 0.0f);
    LNV_CHECK(mb.y + mb.h <= 480.5f);
    LNV_CHECK(last_b.y + last_b.h > mb.y + mb.h); /* must overflow when unopened */

    /* End moves focus to last item and scrolls it inside window bounds. */
    ev = wo_key_ev(LNV_KEY_END, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), items[39]));
    last_b = lnv_node_window_bounds(ui, items[39]);
    LNV_CHECK(last_b.y >= mb.y && last_b.y + last_b.h <= mb.y + mb.h + 0.5f);
    LNV_CHECK(last_b.y + last_b.h <= 480.5f);

    /* Home returns to first item at top. */
    ev = wo_key_ev(LNV_KEY_HOME, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), items[0]));
    first_b = lnv_node_window_bounds(ui, items[0]);
    LNV_CHECK(first_b.y >= mb.y && first_b.y + first_b.h <= mb.y + mb.h + 0.5f);

    /* Wheel scroll down moves items upward; check top stays inside menu. */
    y_before = first_b.y;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = t_ns;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = mb.x + mb.w * 0.5f;
    ev.u.pointer.y = mb.y + mb.h * 0.5f;
    ev.u.pointer.wheel_y = -2.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 16000000LL;
    y_after = lnv_node_window_bounds(ui, items[0]).y;
    LNV_CHECK(y_after < y_before - 1.0f && y_after > y_before - 48.0f); /* on its way */
    for (i = 0; i < 40; ++i, t_ns += 16000000LL) wo_step(ui, 640.0f, 480.0f, t_ns);
    y_after = lnv_node_window_bounds(ui, items[0]).y;
    LNV_CHECK(fabsf(y_before - y_after - 96.0f) < 0.5f);

    /* Closed and opened again, it begins at the top. */
    lnv_menu_close(ui, menu);
    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_menu_open_context(ui, menu, btn, lnv_vec2(100.0f, 100.0f)));
    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK(fabsf(lnv_node_window_bounds(ui, items[0]).y - y_before) < 0.5f);
    ev.timestamp_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    for (i = 0; i < 40; ++i, t_ns += 16000000LL) wo_step(ui, 640.0f, 480.0f, t_ns);

    /* Wheel back to top resets position cleanly. */
    ev.u.pointer.wheel_y = 10.0f;
    ev.timestamp_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    for (i = 0; i < 40; ++i, t_ns += 16000000LL) wo_step(ui, 640.0f, 480.0f, t_ns);
    LNV_CHECK(fabsf(lnv_node_window_bounds(ui, items[0]).y - y_before) < 0.5f);

    /* Bottom arrow band hit-test returns menu itself, and hover-scroll advances with zero heap allocations. */
    hit = lnv_ui_hit_test(ui, lnv_vec2(mb.x + mb.w * 0.5f, mb.y + mb.h - 10.0f));
    LNV_CHECK(lnv_node_eq(hit, menu));
    ev = wo_ptr_ev(LNV_EVENT_POINTER_MOVE, 0u, mb.x + mb.w * 0.5f, mb.y + mb.h - 10.0f, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 35000000LL;
    y_before = lnv_node_window_bounds(ui, items[0]).y;
    ca.alloc_count = 0u;
    ca.realloc_count = 0u;
    for (i = 0; i < 10; ++i) {
        wo_step(ui, 640.0f, 480.0f, t_ns);
        t_ns += 35000000LL;
    }
    y_after = lnv_node_window_bounds(ui, items[0]).y;
    LNV_CHECK(y_after < y_before - 10.0f);
    LNV_CHECK_EQ_U64(ca.alloc_count, 0u);
    LNV_CHECK_EQ_U64(ca.realloc_count, 0u);

    /* Top arrow band scrolls back up with zero allocations. */
    y_before = y_after;
    ev = wo_ptr_ev(LNV_EVENT_POINTER_MOVE, 0u, mb.x + mb.w * 0.5f, mb.y + 10.0f, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 35000000LL;
    ca.alloc_count = 0u;
    ca.realloc_count = 0u;
    for (i = 0; i < 10; ++i) {
        wo_step(ui, 640.0f, 480.0f, t_ns);
        t_ns += 35000000LL;
    }
    y_after = lnv_node_window_bounds(ui, items[0]).y;
    LNV_CHECK(y_after > y_before + 10.0f);
    LNV_CHECK_EQ_U64(ca.alloc_count, 0u);
    LNV_CHECK_EQ_U64(ca.realloc_count, 0u);

    /* Leave arrow band and reset to top; open overflowing submenu via Right on item 0. */
    ev = wo_key_ev(LNV_KEY_HOME, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 16000000LL;
    ev = wo_key_ev(LNV_KEY_RIGHT, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 16000000LL;
    smb = lnv_node_window_bounds(ui, sub_menu);
    sub_y0 = lnv_node_window_bounds(ui, sub_items[0]).y;
    LNV_CHECK(smb.y >= 0.0f && smb.y + smb.h <= 480.5f);
    ev = wo_key_ev(LNV_KEY_END, 0u, t_ns);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 16000000LL;
    sub_last_b = lnv_node_window_bounds(ui, sub_items[39]);
    LNV_CHECK(sub_last_b.y >= smb.y && sub_last_b.y + sub_last_b.h <= smb.y + smb.h + 0.5f);
    LNV_CHECK(lnv_node_window_bounds(ui, sub_items[0]).y < sub_y0 - 1.0f);

    /* Repeated Down arrow steps past viewport bottom keep focused item visible inside menu bounds. */
    for (i = 0; i < 30; ++i) {
        LnvRect fb;
        ev = wo_key_ev(LNV_KEY_DOWN, 0u, t_ns);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wo_step(ui, 640.0f, 480.0f, t_ns);
        t_ns += 16000000LL;
        fb = lnv_node_window_bounds(ui, lnv_ui_focused(ui));
        LNV_CHECK(fb.y >= mb.y && fb.y + fb.h <= mb.y + mb.h + 0.5f);
    }

    /* Repeated Up arrow steps back toward top keep focused item visible inside menu bounds. */
    for (i = 0; i < 30; ++i) {
        LnvRect fb;
        ev = wo_key_ev(LNV_KEY_UP, 0u, t_ns);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wo_step(ui, 640.0f, 480.0f, t_ns);
        t_ns += 16000000LL;
        fb = lnv_node_window_bounds(ui, lnv_ui_focused(ui));
        LNV_CHECK(fb.y >= mb.y && fb.y + fb.h <= mb.y + mb.h + 0.5f);
    }

    /* Close and reopen resets scroll offset to 0. */
    lnv_menu_close(ui, menu);
    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_menu_open_context(ui, menu, btn, lnv_vec2(100.0f, 100.0f)));
    wo_step(ui, 640.0f, 480.0f, t_ns);
    t_ns += 16000000LL;
    mb = lnv_node_window_bounds(ui, menu);
    first_b = lnv_node_window_bounds(ui, items[0]);
    LNV_CHECK(first_b.y >= mb.y && first_b.y + first_b.h <= mb.y + mb.h + 0.5f);
    LNV_CHECK(lnv_node_window_bounds(ui, items[39]).y + lnv_node_window_bounds(ui, items[39]).h > mb.y + mb.h);

    /* So it does for a long submenu that the pointer opens, which moves the focus to none of its items. */
    for (i = 0; i < 2; ++i) {
        first_b = lnv_node_window_bounds(ui, items[0]);
        wo_click(ui, first_b.x + 20.0f, first_b.y + first_b.h * 0.5f, 640.0f, 480.0f, &t_ns);
        smb = lnv_node_window_bounds(ui, sub_menu);
        y_before = lnv_node_window_bounds(ui, sub_items[0]).y;
        LNV_CHECK(smb.h > 100.0f && y_before >= smb.y && y_before < smb.y + 30.0f);
        ev = wo_ptr_ev(LNV_EVENT_POINTER_WHEEL, 0u, smb.x + smb.w * 0.5f, smb.y + smb.h * 0.5f, t_ns);
        ev.u.pointer.wheel_y = -4.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        for (k = 0; k < 60; ++k) { /* it glides */
            wo_step(ui, 640.0f, 480.0f, t_ns);
            t_ns += 16000000LL;
        }
        LNV_CHECK(lnv_node_window_bounds(ui, sub_items[0]).y < y_before - 50.0f);
        lnv_menu_close(ui, menu);
        wo_step(ui, 640.0f, 480.0f, t_ns);
        t_ns += 16000000LL;
        LNV_CHECK_OK(lnv_menu_open_context(ui, menu, btn, lnv_vec2(100.0f, 100.0f)));
        wo_step(ui, 640.0f, 480.0f, t_ns);
        t_ns += 16000000LL;
    }

    lnv_node_destroy(ui, menu);
    lnv_node_destroy(ui, sub_menu);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void wo_read_rgba_(LnvGpuDevice *dev, LnvGpuTexture tex, uint32_t w, uint32_t h, unsigned char *out_rgba)
{
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0u};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint32_t pitch = (w * 4u + 255u) & ~255u;
    unsigned char *raw = (unsigned char *)malloc((size_t)pitch * (size_t)h);
    uint32_t y;
    LNV_REQUIRE(raw != NULL);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * (uint64_t)h;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = w;
    reg.height = h;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, rb, 0u, pitch);
    LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, raw, (uint64_t)pitch * (uint64_t)h) == LNV_OK);
    for (y = 0u; y < h; ++y) {
        memcpy(out_rgba + (size_t)y * (size_t)w * 4u, raw + (size_t)y * (size_t)pitch, (size_t)w * 4u);
    }
    lnv_gpu_buffer_destroy(dev, rb);
    free(raw);
}

static void test_menu_scroll_offscreen_pixels(void)
{
    struct ModeSpec {
        bool dark;
        float scale;
        bool rtl;
    };
    static const struct ModeSpec k_modes[4] = {
        {false, 1.0f, false},
        {true, 1.0f, false},
        {false, 1.5f, false},
        {false, 1.0f, true},
    };
    LnvContext *ctx = NULL;
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_size = 0u;
    LnvFontSource fsrc;
    LnvFontCollectionDesc fcd;
    size_t mi;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gdd.backend = LNV_GPU_BACKEND_AUTO;
#if !defined(__APPLE__) && !defined(__ANDROID__)
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    if (lnv_gpu_device_create(ctx, &gdd, &dev) != LNV_OK) {
        gdd.flags = 0u;
        if (lnv_gpu_device_create(ctx, &gdd, &dev) != LNV_OK) {
            lnv_context_destroy(ctx);
            return;
        }
    }
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_size);
    LNV_REQUIRE(ttf != NULL && ttf_size > 0u);
    memset(&fsrc, 0, sizeof(fsrc));
    memset(&fcd, 0, sizeof(fcd));
    fsrc.data = ttf;
    fsrc.data_size = ttf_size;
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &fsrc;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);

    for (mi = 0u; mi < 4u; ++mi) {
        const struct ModeSpec *mspec = &k_modes[mi];
        const float lw = 360.0f;
        const float lh = 260.0f;
        const uint32_t pw = (uint32_t)ceilf(lw * mspec->scale);
        const uint32_t ph = (uint32_t)ceilf(lh * mspec->scale);
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        LnvTheme *th = NULL;
        LnvNode root, anchor, menu, sub_dummy;
        LnvNode items[28];
        LnvEvent ev;
        LnvGpuTextureDesc td;
        LnvGpuTexture tex = {0u};
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        unsigned char *px = (unsigned char *)malloc((size_t)pw * (size_t)ph * 4u);
        LnvRect mb;
        uint32_t x, y;
        uint32_t red_outside = 0u, red_top_band = 0u, red_bot_band = 0u;
        uint32_t top_arrow_ink = 0u, bot_arrow_ink = 0u;
        unsigned char bg_r, bg_g, bg_b;
        int64_t t_ns = 10000000LL;
        char label[32];
        int i;

        LNV_REQUIRE(px != NULL);
        ud.render2d = r2d;
        ud.text = te;
        ud.fonts = fc;
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                    LNV_OK);
        if (mspec->dark) {
            LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, NULL, &th) == LNV_OK);
            LNV_CHECK_OK(lnv_ui_set_theme(ui, th));
        }
        root = lnv_ui_root(ui);
        if (mspec->rtl) {
            LNV_CHECK_OK(lnv_node_set_enum(ui, root, LNV_PROP_DIRECTION, 2u /* rtl */));
        }
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &anchor));
        LNV_CHECK_OK(lnv_node_set_string(ui, anchor, LNV_PROP_TEXT, "Menu"));
        LNV_CHECK_OK(lnv_node_append(ui, root, anchor));

        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU, &sub_dummy));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU, &menu));
        for (i = 0; i < 28; ++i) {
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &items[i]));
            (void)snprintf(label, sizeof(label), "Menu Item %02d", i);
            LNV_CHECK_OK(lnv_node_set_string(ui, items[i], LNV_PROP_TEXT, label));
            if (i == 0 || i == 27) {
                LnvValue cv;
                memset(&cv, 0, sizeof(cv));
                cv.type = LNV_VALUE_BRUSH;
                cv.u.brush = lnv_paint_solid(lnv_color8(255u, 0u, 0u, 255u));
                LNV_CHECK_OK(lnv_node_set(ui, items[i], LNV_PROP_BACKGROUND, &cv));
            }
            if (i == 2) {
                LNV_CHECK_OK(lnv_node_set_bool(ui, items[i], LNV_PROP_CHECKABLE, true));
                LNV_CHECK_OK(lnv_node_set_bool(ui, items[i], LNV_PROP_CHECKED, true));
                LNV_CHECK_OK(lnv_node_set_string(ui, items[i], LNV_PROP_SHORTCUT_TEXT, "Ctrl+S"));
            }
            if (i == 3) {
                LnvValue nv;
                memset(&nv, 0, sizeof(nv));
                nv.type = LNV_VALUE_NODE;
                nv.u.node = sub_dummy;
                LNV_CHECK_OK(lnv_node_set(ui, items[i], LNV_PROP_SUBMENU, &nv));
            }
            LNV_CHECK_OK(lnv_node_append(ui, menu, items[i]));
        }

        fi.width = lw;
        fi.height = lh;
        fi.content_scale = mspec->scale;
        fi.time_ns = t_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        t_ns += 16000000LL;

        LNV_CHECK_OK(lnv_menu_open_context(ui, menu, anchor, lnv_vec2(mspec->rtl ? 260.0f : 80.0f, 10.0f)));
        fi.time_ns = t_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        t_ns += 16000000LL;

        mb = lnv_node_window_bounds(ui, menu);
        /* Scroll partway down so item 0 (red) is clipped above top band and item 27 (red) is below bottom band. */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_WHEEL;
        ev.timestamp_ns = t_ns;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.x = mb.x + mb.w * 0.5f;
        ev.u.pointer.y = mb.y + mb.h * 0.5f;
        ev.u.pointer.wheel_y = -2.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        fi.time_ns = t_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        mb = lnv_node_window_bounds(ui, menu);

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = pw;
        td.height = ph;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = tex;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.clear_color = lnv_color8(240u, 242u, 246u, 255u);
        rt.content_scale = mspec->scale;
        rt.time_ns = fi.time_ns;
        LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
        wo_read_rgba_(dev, tex, pw, ph, px);

        /* Sample menu surface background color inside the top arrow band left corner. */
        {
            uint32_t sx = (uint32_t)((mb.x + 12.0f) * mspec->scale);
            uint32_t sy = (uint32_t)((mb.y + 12.0f) * mspec->scale);
            const unsigned char *bp = px + ((size_t)sy * (size_t)pw + sx) * 4u;
            bg_r = bp[0];
            bg_g = bp[1];
            bg_b = bp[2];
        }

        /* Assert zero red bleed outside menu bounds and inside both arrow bands. */
        {
            uint32_t mx0 = (uint32_t)floorf(fmaxf(0.0f, mb.x * mspec->scale));
            uint32_t my0 = (uint32_t)floorf(fmaxf(0.0f, mb.y * mspec->scale));
            uint32_t mx1 = (uint32_t)ceilf(fminf((float)pw, (mb.x + mb.w) * mspec->scale));
            uint32_t my1 = (uint32_t)ceilf(fminf((float)ph, (mb.y + mb.h) * mspec->scale));
            uint32_t top_end = (uint32_t)floorf((mb.y + 20.0f) * mspec->scale);
            uint32_t bot_start = (uint32_t)ceilf((mb.y + mb.h - 20.0f) * mspec->scale);
            for (y = 0u; y < ph; ++y) {
                for (x = 0u; x < pw; ++x) {
                    const unsigned char *p = px + ((size_t)y * (size_t)pw + x) * 4u;
                    bool is_red = (p[0] > 200u && p[1] < 45u && p[2] < 45u);
                    if (x < mx0 || x >= mx1 || y < my0 || y >= my1) {
                        if (is_red) red_outside++;
                    } else if (y < top_end) {
                        if (is_red) red_top_band++;
                    } else if (y >= bot_start) {
                        if (is_red) red_bot_band++;
                    }
                }
            }
            /* Assert chevron arrow ink pixels present near center of both top and bottom arrow bands. */
            {
                uint32_t cx0 = (uint32_t)floorf((mb.x + mb.w * 0.5f - 10.0f) * mspec->scale);
                uint32_t cx1 = (uint32_t)ceilf((mb.x + mb.w * 0.5f + 10.0f) * mspec->scale);
                uint32_t ty0 = (uint32_t)floorf((mb.y + 5.0f) * mspec->scale);
                uint32_t ty1 = (uint32_t)ceilf((mb.y + 22.0f) * mspec->scale);
                uint32_t by0 = (uint32_t)floorf((mb.y + mb.h - 22.0f) * mspec->scale);
                uint32_t by1 = (uint32_t)ceilf((mb.y + mb.h - 5.0f) * mspec->scale);
                for (y = ty0; y < ty1 && y < ph; ++y) {
                    for (x = cx0; x < cx1 && x < pw; ++x) {
                        const unsigned char *p = px + ((size_t)y * (size_t)pw + x) * 4u;
                        int diff = abs((int)p[0] - (int)bg_r) + abs((int)p[1] - (int)bg_g) + abs((int)p[2] - (int)bg_b);
                        if (diff > 32) top_arrow_ink++;
                    }
                }
                for (y = by0; y < by1 && y < ph; ++y) {
                    for (x = cx0; x < cx1 && x < pw; ++x) {
                        const unsigned char *p = px + ((size_t)y * (size_t)pw + x) * 4u;
                        int diff = abs((int)p[0] - (int)bg_r) + abs((int)p[1] - (int)bg_g) + abs((int)p[2] - (int)bg_b);
                        if (diff > 32) bot_arrow_ink++;
                    }
                }
            }
        }
        LNV_CHECK_EQ_U64(red_outside, 0u);
        LNV_CHECK_EQ_U64(red_top_band, 0u);
        LNV_CHECK_EQ_U64(red_bot_band, 0u);
        LNV_CHECK(top_arrow_ink > 4u);
        LNV_CHECK(bot_arrow_ink > 4u);

        lnv_gpu_texture_destroy(dev, tex);
        free(px);
        lnv_node_destroy(ui, menu);
        lnv_node_destroy(ui, sub_dummy);
        if (th != NULL) lnv_theme_release(th);
        lnv_ui_destroy(ui);
    }

    lnv_font_collection_release(fc);
    free(ttf);
    lnv_text_engine_destroy(te);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* KI-350: hover Tooltip must draw text-colored pixels inside the tooltip box in both LTR and RTL. */
static void test_tooltip_rtl_text_pixels(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_size = 0u;
    LnvFontSource fsrc;
    LnvFontCollectionDesc fcd;
    int dir_i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gdd.backend = LNV_GPU_BACKEND_AUTO;
#if !defined(__APPLE__) && !defined(__ANDROID__)
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    if (lnv_gpu_device_create(ctx, &gdd, &dev) != LNV_OK) {
        gdd.flags = 0u;
        if (lnv_gpu_device_create(ctx, &gdd, &dev) != LNV_OK) {
            lnv_context_destroy(ctx);
            return;
        }
    }
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_size);
    LNV_REQUIRE(ttf != NULL && ttf_size > 0u);
    memset(&fsrc, 0, sizeof(fsrc));
    memset(&fcd, 0, sizeof(fcd));
    fsrc.data = ttf;
    fsrc.data_size = ttf_size;
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &fsrc;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);

    for (dir_i = 0; dir_i < 2; ++dir_i) {
        const uint32_t pw = 360u, ph = 160u;
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        LnvTheme *base_th = NULL;
        LnvTheme *th = NULL;
        LnvNode root, abs_box, btn;
        LnvEvent ev;
        LnvGpuTextureDesc td;
        LnvGpuTexture tex = {0u};
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        unsigned char *px = (unsigned char *)malloc((size_t)pw * (size_t)ph * 4u);
        LnvRect btn_b;
        uint32_t x, y, box_px = 0u, red_inside = 0u, red_outside = 0u;
        uint32_t min_x = pw, max_x = 0u, min_y = ph, max_y = 0u;

        LNV_REQUIRE(px != NULL);
        ud.render2d = r2d;
        ud.text = te;
        ud.fonts = fc;
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
        LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &base_th) == LNV_OK);
        {
            LnvThemeToken toks[2];
            LnvThemeDesc thd = lnv_theme_desc_default();
            LnvValue v_fg, v_bg;
            memset(&v_fg, 0, sizeof(v_fg));
            memset(&v_bg, 0, sizeof(v_bg));
            v_fg.type = LNV_VALUE_COLOR;
            v_fg.u.color = lnv_color8(220u, 20u, 20u, 255u);
            v_bg.type = LNV_VALUE_COLOR;
            v_bg.u.color = lnv_color8(40u, 210u, 60u, 255u);
            toks[0].name = "color.text";
            toks[0].value = v_fg;
            toks[1].name = "color.surface.tooltip";
            toks[1].value = v_bg;
            thd.base = base_th;
            thd.tokens = toks;
            thd.token_count = 2u;
            LNV_REQUIRE(lnv_theme_create(ctx, &thd, &th) == LNV_OK);
            LNV_CHECK_OK(lnv_ui_set_theme(ui, th));
        }

        root = lnv_ui_root(ui);
        LNV_CHECK_OK(lnv_node_set_enum(ui, root, LNV_PROP_DIRECTION, dir_i == 0 ? 1u : 2u));
        LNV_CHECK_OK(lnv_node_set_string(ui, root, LNV_PROP_FONT_FAMILY, "LnvTestSans"));
        LNV_CHECK_OK(lnv_node_set_color(ui, root, LNV_PROP_FOREGROUND, lnv_color8(220u, 20u, 20u, 255u)));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &abs_box) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, abs_box, LNV_PROP_WIDTH, lnv_length_dp((float)pw)));
        LNV_CHECK_OK(lnv_node_set_length(ui, abs_box, LNV_PROP_HEIGHT, lnv_length_dp((float)ph)));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_TEXT, "OK"));
        LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_TOOL_TIP, "Save document"));
        LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(20.0f)));
        LNV_REQUIRE(lnv_node_append(ui, abs_box, btn) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, root, abs_box) == LNV_OK);

        fi.width = (float)pw;
        fi.height = (float)ph;
        fi.content_scale = 1.0f;
        fi.time_ns = 10000000ll;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        btn_b = lnv_node_window_bounds(ui, btn);

        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.timestamp_ns = fi.time_ns;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.x = btn_b.x + btn_b.w * 0.5f;
        ev.u.pointer.y = btn_b.y + btn_b.h * 0.5f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        fi.time_ns += 16000000ll;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        fi.time_ns += 650000000ll; /* past 500ms hover delay */
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = pw;
        td.height = ph;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = tex;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.clear_color = lnv_color8(240u, 242u, 246u, 255u);
        rt.content_scale = 1.0f;
        rt.time_ns = fi.time_ns;
        LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
        wo_read_rgba_(dev, tex, pw, ph, px);

        /* Find the tooltip box below the button (y >= btn bottom + 2), then confirm red text pixels sit inside it. */
        {
            uint32_t y_start = (uint32_t)ceilf(btn_b.y + btn_b.h + 2.0f);
            for (y = y_start; y < ph; ++y) {
                for (x = 0u; x < pw; ++x) {
                    const unsigned char *p = px + ((size_t)y * (size_t)pw + x) * 4u;
                    int bg_diff = abs((int)p[0] - 240) + abs((int)p[1] - 242) + abs((int)p[2] - 246);
                    if (bg_diff > 36) {
                        box_px++;
                        if (x < min_x) min_x = x;
                        if (x > max_x) max_x = x;
                        if (y < min_y) min_y = y;
                        if (y > max_y) max_y = y;
                    }
                }
            }
            LNV_CHECK(box_px >= 200u);
            LNV_CHECK(min_x < max_x && min_y < max_y);
            for (y = y_start; y < ph; ++y) {
                for (x = 0u; x < pw; ++x) {
                    const unsigned char *p = px + ((size_t)y * (size_t)pw + x) * 4u;
                    if (p[0] > 150u && (int)p[0] - (int)p[1] > 45 && (int)p[0] - (int)p[2] > 45) {
                        if (x >= min_x && x <= max_x && y >= min_y && y <= max_y) red_inside++;
                        else red_outside++;
                    }
                }
            }
            LNV_CHECK(red_inside >= 20u);
            LNV_CHECK_EQ_U64(red_outside, 0u);
        }

        lnv_gpu_texture_destroy(dev, tex);
        free(px);
        lnv_theme_release(th);
        lnv_theme_release(base_th);
        lnv_ui_destroy(ui);
    }

    lnv_font_collection_release(fc);
    free(ttf);
    lnv_text_engine_destroy(te);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* KI-317: RTL TabView right-aligns tabs when they fit and anchors tab 0 to the right edge when overflowing. */
static void test_tab_view_rtl_alignment_and_scroll(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, tv;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvSemanticInfo si0, si1, si2, si_last;
    int64_t t_ns = 10000000LL;
    uint32_t i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
    si0 = si1 = si2 = si_last = lnv_semantic_info_init();

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_set_enum(ui, root, LNV_PROP_DIRECTION, 2u)); /* RTL */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
    LNV_REQUIRE(lnv_node_append(ui, root, tv) == LNV_OK);

    /* 1. Fitting case: 3 short tabs in a 300 DIP RTL bar. */
    for (i = 0u; i < 3u; ++i) {
        LnvNode pg;
        char title[16];
        snprintf(title, sizeof(title), "Tab %u", i);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &pg) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, pg, LNV_PROP_TAB_VIEW_TITLE, title));
        LNV_REQUIRE(lnv_node_append(ui, tv, pg) == LNV_OK);
    }

    fi.width = 300.0f;
    fi.height = 120.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tv, 1u), &si0));
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tv, 2u), &si1));
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tv, 3u), &si2));
    /* Default start alignment in RTL: tab 0 flush right at 300, tab 1 left of tab 0, tab 2 left of tab 1. */
    LNV_CHECK_NEAR(si0.bounds_dip.x + si0.bounds_dip.w, 300.0f, 1.0f);
    LNV_CHECK_NEAR(si1.bounds_dip.x + si1.bounds_dip.w, si0.bounds_dip.x, 1.0f);
    LNV_CHECK_NEAR(si2.bounds_dip.x + si2.bounds_dip.w, si1.bounds_dip.x, 1.0f);
    LNV_CHECK(si2.bounds_dip.x > 20.0f);

    /* Center alignment in RTL. */
    LNV_CHECK_OK(lnv_node_set_enum(ui, tv, LNV_PROP_TAB_BAR_ALIGNMENT, 1u));
    fi.time_ns = t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tv, 1u), &si0));
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tv, 3u), &si2));
    LNV_CHECK_NEAR(si2.bounds_dip.x, 300.0f - (si0.bounds_dip.x + si0.bounds_dip.w), 1.0f);

    /* End alignment in RTL: left-aligned (tab 2 flush left at 0). */
    LNV_CHECK_OK(lnv_node_set_enum(ui, tv, LNV_PROP_TAB_BAR_ALIGNMENT, 2u));
    fi.time_ns = t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tv, 1u), &si0));
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tv, 3u), &si2));
    LNV_CHECK_NEAR(si2.bounds_dip.x, 0.0f, 1.0f);
    LNV_CHECK(si0.bounds_dip.x + si0.bounds_dip.w < 280.0f);

    /* 2. Overflow case: add 9 more tabs (12 total), restore start alignment. */
    LNV_CHECK_OK(lnv_node_set_enum(ui, tv, LNV_PROP_TAB_BAR_ALIGNMENT, 0u));
    for (i = 3u; i < 12u; ++i) {
        LnvNode pg;
        char title[24];
        snprintf(title, sizeof(title), "LongTab %u", i);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &pg) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, pg, LNV_PROP_TAB_VIEW_TITLE, title));
        LNV_REQUIRE(lnv_node_append(ui, tv, pg) == LNV_OK);
    }
    fi.time_ns = t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* At offset 0, tab 0 must sit flush against the right arrow (x + w == 300 - 24 = 276, minus border),
       and the last tab must lie off to the left. */
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tv, 1u), &si0));
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tv, 12u), &si_last));
    LNV_CHECK_NEAR(si0.bounds_dip.x + si0.bounds_dip.w, 300.0f - 24.0f, 1.5f);
    LNV_CHECK(si0.bounds_dip.x >= 24.0f);
    LNV_CHECK(si_last.bounds_dip.x < 0.0f);

    /* Clicking the left arrow scrolls leftward to reveal later tabs (tab 0 shifts right, tab 11 shifts right into view). */
    {
        float x0_before = si0.bounds_dip.x;
        float xlast_before = si_last.bounds_dip.x;
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = t_ns += 16000000LL;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.x = 10.0f;
        ev.u.pointer.y = 16.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        fi.time_ns = t_ns += 16000000LL;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tv, 1u), &si0));
        LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tv, 12u), &si_last));
        LNV_CHECK(si0.bounds_dip.x > x0_before + 10.0f);
        LNV_CHECK(si_last.bounds_dip.x > xlast_before + 10.0f);
    }

    /* Selecting the last tab scrolls all the way left so tab 11 sits flush against the left arrow (x == 24 + border). */
    LNV_CHECK_OK(lnv_node_set_int(ui, tv, LNV_PROP_SELECTED_INDEX, 11));
    fi.time_ns = t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tv, 1u), &si0));
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tv, 12u), &si_last));
    LNV_CHECK_NEAR(si_last.bounds_dip.x, 24.0f, 1.5f);
    LNV_CHECK(si0.bounds_dip.x > 300.0f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct WoCtxOpenState_ {
    LnvNode menu;
    LnvNode anchor;
    uint32_t hits[6];
} WoCtxOpenState_;

static void wo_ctx_open_on_ptr_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WoCtxOpenState_ *s = (WoCtxOpenState_ *)user;
    if (ev->input != NULL && ev->input->u.pointer.button == LNV_BUTTON_RIGHT) {
        (void)lnv_menu_open_context(ui, s->menu, s->anchor, lnv_vec2(40.0f, 40.0f));
        ev->handled = true;
    }
}

static void wo_ctx_open_on_key_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    WoCtxOpenState_ *s = (WoCtxOpenState_ *)user;
    if (ev->input != NULL && ev->input->u.key.key == LNV_KEY_FROM_SCANCODE(67u) &&
        (ev->input->u.key.mods & LNV_MOD_SHIFT) != 0u) {
        (void)lnv_menu_open_context(ui, s->menu, s->anchor, lnv_vec2(40.0f, 40.0f));
        ev->handled = true;
    }
}

static void wo_ctx_item_hit_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    uint32_t *counter = (uint32_t *)user;
    (void)ui;
    (void)ev;
    (*counter)++;
}

static void wo_draw_to_rgba_(LnvGpuDevice *dev, LnvRender2D *r2d, LnvUi *ui, uint32_t pw, uint32_t ph, int64_t t_ns,
                             unsigned char *out_px)
{
    LnvGpuTextureDesc td;
    LnvGpuTexture tex;
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    tex.id = 0u;
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = pw;
    td.height = ph;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(240u, 242u, 246u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = t_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
    wo_read_rgba_(dev, tex, pw, ph, out_px);
    lnv_gpu_texture_destroy(dev, tex);
}

static uint32_t wo_count_red_diff_in_rect_(const unsigned char *a, const unsigned char *b, uint32_t pw, uint32_t ph,
                                           LnvRect r)
{
    uint32_t x0 = r.x > 0.0f ? (uint32_t)floorf(r.x) : 0u;
    uint32_t y0 = r.y > 0.0f ? (uint32_t)floorf(r.y) : 0u;
    uint32_t x1 = (uint32_t)ceilf(r.x + r.w);
    uint32_t y1 = (uint32_t)ceilf(r.y + r.h);
    uint32_t x, y, diff = 0u;
    if (x1 > pw) x1 = pw;
    if (y1 > ph) y1 = ph;
    for (y = y0; y < y1; ++y) {
        for (x = x0; x < x1; ++x) {
            const unsigned char *pa = a + ((size_t)y * (size_t)pw + x) * 4u;
            const unsigned char *pb = b + ((size_t)y * (size_t)pw + x) * 4u;
            int d = abs((int)pa[0] - (int)pb[0]) + abs((int)pa[1] - (int)pb[1]) + abs((int)pa[2] - (int)pb[2]);
            if (d > 40) diff++;
        }
    }
    return diff;
}

/* KI-331: context menu mnemonics (unique/duplicate/first-letter) + keyboard-only underline pixels. */
static void test_menu_mnemonics_context_and_underline(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvUi *ui = NULL;
    LnvTheme *base_th = NULL, *th = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, col, btn, menu, items[6];
    WoCtxOpenState_ cs;
    LnvEvent ev;
    LnvSemantics sem;
    LnvRect item1_b;
    uint8_t *ttf = NULL;
    size_t ttf_len = 0u;
    uint32_t pw = 320u, ph = 240u;
    unsigned char *px_mouse = NULL, *px_kb = NULL;
    int64_t t_ns = 10000000LL;
    uint32_t i;

    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvFontSource fsrc;
    LnvFontCollectionDesc fcd;
    memset(&cs, 0, sizeof(cs));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gdd.backend = LNV_GPU_BACKEND_AUTO;
#if !defined(__APPLE__) && !defined(__ANDROID__)
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    if (lnv_gpu_device_create(ctx, &gdd, &dev) != LNV_OK) {
        gdd.flags = 0u;
        if (lnv_gpu_device_create(ctx, &gdd, &dev) != LNV_OK) {
            lnv_context_destroy(ctx);
            return;
        }
    }
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_len);
    LNV_REQUIRE(ttf != NULL && ttf_len > 0u);
    memset(&fsrc, 0, sizeof(fsrc));
    memset(&fcd, 0, sizeof(fcd));
    fsrc.data = ttf;
    fsrc.data_size = ttf_len;
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &fsrc;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);

    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &base_th) == LNV_OK);
    {
        LnvThemeToken tok;
        LnvThemeDesc thd = lnv_theme_desc_default();
        LnvValue v_fg;
        memset(&v_fg, 0, sizeof(v_fg));
        v_fg.type = LNV_VALUE_COLOR;
        v_fg.u.color = lnv_color8(220u, 20u, 20u, 255u);
        tok.name = "color.text";
        tok.value = v_fg;
        thd.base = base_th;
        thd.tokens = &tok;
        thd.token_count = 1u;
        LNV_REQUIRE(lnv_theme_create(ctx, &thd, &th) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_set_theme(ui, th));
    }

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_set_string(ui, root, LNV_PROP_FONT_FAMILY, "LnvTestSans"));
    LNV_CHECK_OK(lnv_node_set_color(ui, root, LNV_PROP_FOREGROUND, lnv_color8(220u, 20u, 20u, 255u)));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_TEXT, "Target"));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, col, btn));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU, &menu) == LNV_OK);
    {
        static const char *const k_labels[6] = {
            "Copy", "&Delete", "&Add", "&Apply", "Cut", "R&&D"
        };
        for (i = 0u; i < 6u; ++i) {
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &items[i]) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(ui, items[i], LNV_PROP_TEXT, k_labels[i]));
            LNV_CHECK_OK(lnv_node_on(ui, items[i], LNV_UI_EVENT_CLICK, 0u, wo_ctx_item_hit_, &cs.hits[i], NULL));
            LNV_CHECK_OK(lnv_node_append(ui, menu, items[i]));
        }
    }
    cs.menu = menu;
    cs.anchor = btn;
    LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_POINTER_DOWN, 0u, wo_ctx_open_on_ptr_, &cs, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_KEY_DOWN, 0u, wo_ctx_open_on_key_, &cs, NULL));

    wo_step(ui, (float)pw, (float)ph, t_ns);
    t_ns += 16000000LL;

    /* Semantic names strip '&' and unescape '&&'. */
    LNV_CHECK_OK(lnv_ui_semantics(ui, items[1], &sem));
    LNV_CHECK(sem.name != NULL && strcmp(sem.name, "Delete") == 0);
    LNV_CHECK_OK(lnv_ui_semantics(ui, items[5], &sem));
    LNV_CHECK(sem.name != NULL && strcmp(sem.name, "R&D") == 0);
    {
        /* An '&' without a letter behind it marks none, so it stays. */
        static const char *const k_amp[7][2] = {
            {"Save & Exit", "Save & Exit"}, {"Save && Exit", "Save & Exit"}, {"&Save & Exit", "Save & Exit"},
            {"Copy &", "Copy &"},           {"&", "&"},                     {"&&&Up", "&Up"},
            {"\xE5\xA4\x8D\xE5\x88\xB6(&C)", "\xE5\xA4\x8D\xE5\x88\xB6(C)"}
        };
        for (i = 0u; i < 7u; ++i) {
            LNV_CHECK_OK(lnv_node_set_string(ui, items[0], LNV_PROP_TEXT, k_amp[i][0]));
            LNV_CHECK_OK(lnv_ui_semantics(ui, items[0], &sem));
            LNV_CHECK(sem.name != NULL && strcmp(sem.name, k_amp[i][1]) == 0);
        }
        LNV_CHECK_OK(lnv_node_set_string(ui, items[0], LNV_PROP_TEXT, "Copy"));
    }

    px_mouse = (unsigned char *)malloc((size_t)pw * (size_t)ph * 4u);
    px_kb = (unsigned char *)malloc((size_t)pw * (size_t)ph * 4u);
    LNV_REQUIRE(px_mouse != NULL && px_kb != NULL);

    /* 1. Open context menu by right-click: NO underline on item 1 ("&Delete"). */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = t_ns;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_RIGHT;
    ev.u.pointer.x = 20.0f;
    ev.u.pointer.y = 16.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.timestamp_ns = t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.button = 0u;
    ev.u.pointer.x = 300.0f;
    ev.u.pointer.y = 220.0f;
    ev.timestamp_ns = t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
    item1_b = lnv_node_window_bounds(ui, items[1]);
    LNV_REQUIRE(item1_b.w > 20.0f && item1_b.h > 10.0f);
    wo_draw_to_rgba_(dev, r2d, ui, pw, ph, t_ns, px_mouse);

    /* Duplicate mnemonic 'a' cycles &Add -> &Apply without executing; first-letter 'c' cycles Copy -> Cut. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = t_ns += 16000000LL;
    ev.u.key.key = (LnvKey)'a';
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, items[2].id);
    LNV_CHECK_EQ_U64(cs.hits[2], 0u);
    ev.timestamp_ns = t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, items[3].id);
    LNV_CHECK_EQ_U64(cs.hits[3], 0u);

    ev.u.key.key = (LnvKey)'c';
    ev.timestamp_ns = t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, items[4].id); /* Cut (after focused items[3]) */
    LNV_CHECK_EQ_U64(cs.hits[4], 0u);
    ev.timestamp_ns = t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, items[0].id); /* Copy */

    /* Unique mnemonic 'd' executes &Delete immediately and closes menu. */
    ev.u.key.key = (LnvKey)'d';
    ev.timestamp_ns = t_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
    LNV_CHECK_EQ_U64(cs.hits[1], 1u);

    /* 2. Open the exact same context menu by keyboard (Shift+F10): draws underline pixels on item 1! */
    LNV_CHECK_OK(lnv_node_focus(ui, btn, LNV_FOCUS_TAB));
    wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = t_ns += 16000000LL;
    ev.u.key.key = LNV_KEY_FROM_SCANCODE(67u);
    ev.u.key.mods = LNV_MOD_SHIFT;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
    wo_draw_to_rgba_(dev, r2d, ui, pw, ph, t_ns, px_kb);
    LNV_CHECK(wo_count_red_diff_in_rect_(px_mouse, px_kb, pw, ph, item1_b) >= 4u);
    lnv_menu_close(ui, menu);
    wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);

    /* 3. MenuBar dropdown underline rule: Alt+F draws underline in dropdown, mouse click does not (auto),
       always draws on mouse click, never omits on Alt+F. */
    {
        LnvNode mb;
        LnvMenuModel *mm = NULL;
        LnvMenuModelItem drop_it[2], top_m;
        LnvCommand c1, c2;
        LnvCommandDesc cd;
        WoMenuLog mlog;
        LnvRect mb_b, drop_item1_b;
        unsigned char *px_mb_mouse = (unsigned char *)malloc((size_t)pw * (size_t)ph * 4u);
        unsigned char *px_mb_kb = (unsigned char *)malloc((size_t)pw * (size_t)ph * 4u);
        unsigned char *px_mb_always = (unsigned char *)malloc((size_t)pw * (size_t)ph * 4u);
        unsigned char *px_mb_never = (unsigned char *)malloc((size_t)pw * (size_t)ph * 4u);
        LNV_REQUIRE(px_mb_mouse != NULL && px_mb_kb != NULL && px_mb_always != NULL && px_mb_never != NULL);

        memset(&mlog, 0, sizeof(mlog));
        cd = lnv_command_desc_default();
        cd.execute = wo_cmd_cb;
        cd.user = &mlog;
        cd.name = "u.open"; cd.label = "Open";
        LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c1));
        cd.name = "u.save"; cd.label = "&Save";
        LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c2));

        memset(drop_it, 0, sizeof(drop_it));
        drop_it[0].kind = LNV_MENU_MODEL_COMMAND; drop_it[0].command_name = "u.open";
        drop_it[1].kind = LNV_MENU_MODEL_COMMAND; drop_it[1].command_name = "u.save";
        memset(&top_m, 0, sizeof(top_m));
        top_m.kind = LNV_MENU_MODEL_SUBMENU; top_m.label_utf8 = "&File"; top_m.children = drop_it; top_m.child_count = 2u;
        LNV_REQUIRE(lnv_menu_model_create(ctx, &top_m, 1u, &mm) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_BAR, &mb) == LNV_OK);
        LNV_CHECK_OK(lnv_menu_bar_set_model(ui, mb, mm));
        LNV_CHECK_OK(lnv_node_append(ui, col, mb));
        wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
        mb_b = lnv_node_window_bounds(ui, mb);

        /* Auto + mouse click on &File */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = t_ns += 16000000LL;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.x = mb_b.x + 15.0f;
        ev.u.pointer.y = mb_b.y + mb_b.h * 0.5f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.type = LNV_EVENT_POINTER_UP;
        ev.timestamp_ns = t_ns += 16000000LL;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.u.pointer.button = 0u;
        ev.u.pointer.x = 300.0f;
        ev.u.pointer.y = 220.0f;
        ev.timestamp_ns = t_ns += 16000000LL;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
        {
            LnvNode focused_mi = lnv_ui_focused(ui);
            LnvNode second_mi = lnv_node_next_sibling(ui, focused_mi);
            LNV_REQUIRE(second_mi.id != 0u);
            drop_item1_b = lnv_node_window_bounds(ui, second_mi);
        }
        wo_draw_to_rgba_(dev, r2d, ui, pw, ph, t_ns, px_mb_mouse);
        /* Close with Escape */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.timestamp_ns = t_ns += 16000000LL;
        ev.u.key.key = LNV_KEY_ESCAPE;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);

        /* Auto + Alt+F */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.timestamp_ns = t_ns += 16000000LL;
        ev.u.key.key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LALT);
        ev.u.key.scancode = LNV_SCANCODE_LALT;
        ev.u.key.mods = LNV_MOD_ALT;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.timestamp_ns = t_ns += 16000000LL;
        ev.u.key.key = (LnvKey)'f';
        ev.u.key.scancode = 0u;
        ev.u.key.mods = LNV_MOD_ALT;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.type = LNV_EVENT_KEY_UP;
        ev.timestamp_ns = t_ns += 16000000LL;
        ev.u.key.key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LALT);
        ev.u.key.scancode = LNV_SCANCODE_LALT;
        ev.u.key.mods = 0u;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
        wo_draw_to_rgba_(dev, r2d, ui, pw, ph, t_ns, px_mb_kb);
        LNV_CHECK(wo_count_red_diff_in_rect_(px_mb_mouse, px_mb_kb, pw, ph, drop_item1_b) >= 4u);
        /* Close with Escape */
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.timestamp_ns = t_ns += 16000000LL;
        ev.u.key.key = LNV_KEY_ESCAPE;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);

        /* Always + mouse click matches Alt+F (underline present). */
        LNV_CHECK_OK(lnv_node_set_enum(ui, mb, LNV_PROP_SHOW_MNEMONICS, LNV_PROP_SHOW_MNEMONICS_ALWAYS));
        wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = t_ns += 16000000LL;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.x = mb_b.x + 15.0f;
        ev.u.pointer.y = mb_b.y + mb_b.h * 0.5f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.type = LNV_EVENT_POINTER_UP;
        ev.timestamp_ns = t_ns += 16000000LL;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.u.pointer.button = 0u;
        ev.u.pointer.x = 300.0f;
        ev.u.pointer.y = 220.0f;
        ev.timestamp_ns = t_ns += 16000000LL;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
        wo_draw_to_rgba_(dev, r2d, ui, pw, ph, t_ns, px_mb_always);
        LNV_CHECK_EQ_U64(wo_count_red_diff_in_rect_(px_mb_kb, px_mb_always, pw, ph, drop_item1_b), 0u);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.timestamp_ns = t_ns += 16000000LL;
        ev.u.key.key = LNV_KEY_ESCAPE;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);

        /* Never + Alt+F matches mouse click in auto (no underline). */
        LNV_CHECK_OK(lnv_node_set_enum(ui, mb, LNV_PROP_SHOW_MNEMONICS, LNV_PROP_SHOW_MNEMONICS_NEVER));
        wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.timestamp_ns = t_ns += 16000000LL;
        ev.u.key.key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LALT);
        ev.u.key.scancode = LNV_SCANCODE_LALT;
        ev.u.key.mods = LNV_MOD_ALT;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.timestamp_ns = t_ns += 16000000LL;
        ev.u.key.key = (LnvKey)'f';
        ev.u.key.scancode = 0u;
        ev.u.key.mods = LNV_MOD_ALT;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.type = LNV_EVENT_KEY_UP;
        ev.timestamp_ns = t_ns += 16000000LL;
        ev.u.key.key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LALT);
        ev.u.key.scancode = LNV_SCANCODE_LALT;
        ev.u.key.mods = 0u;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wo_step(ui, (float)pw, (float)ph, t_ns += 16000000LL);
        wo_draw_to_rgba_(dev, r2d, ui, pw, ph, t_ns, px_mb_never);
        LNV_CHECK_EQ_U64(wo_count_red_diff_in_rect_(px_mb_mouse, px_mb_never, pw, ph, drop_item1_b), 0u);

        free(px_mb_mouse);
        free(px_mb_kb);
        free(px_mb_always);
        free(px_mb_never);
        lnv_menu_model_destroy(mm);
    }

    free(px_mouse);
    free(px_kb);
    lnv_theme_release(th);
    lnv_theme_release(base_th);
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    free(ttf);
    lnv_text_engine_destroy(te);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(ui_widgets_overlays) = {
    {"ui.widgets.overlays.menu_cascade_hover_cycle_command_and_semantics",
     test_menu_cascade_hover_cycle_command_and_semantics},
    {"ui.widgets.overlays.menu_scroll_long_menu_wheel_kb_hover_and_submenu",
     test_menu_scroll_long_menu_wheel_kb_hover_and_submenu},
    {"ui.widgets.overlays.menu_scroll_offscreen_pixels", test_menu_scroll_offscreen_pixels},
    {"ui.widgets.overlays.tooltip_rtl_text_pixels", test_tooltip_rtl_text_pixels},
    {"ui.widgets.overlays.dialog_modal_dismissible_close_nested_and_inheritance",
     test_dialog_modal_dismissible_close_nested_and_inheritance},
    {"ui.widgets.overlays.tab_view_state_visibility_close_semantics_and_overflow",
     test_tab_view_state_visibility_close_semantics_and_overflow},
    {"ui.widgets.overlays.tab_view_steady_state_zero_alloc_switch", test_tab_view_steady_state_zero_alloc_switch},
    {"ui.widgets.overlays.tab_view_destroyed_by_selected_index_write_back",
     test_tab_view_destroyed_by_selected_index_write_back},
    {"ui.widgets.overlays.tab_view_rtl_alignment_and_scroll", test_tab_view_rtl_alignment_and_scroll},
    {"ui.widgets.overlays.menu_mnemonics_context_and_underline", test_menu_mnemonics_context_and_underline},
};
LNV_TEST_SUITE_COUNT(ui_widgets_overlays);
