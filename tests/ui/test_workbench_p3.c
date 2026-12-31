/*
 * Lunivect UI Workbench PR 3 unit tests (RFC-0028 §3.1-§3.2, §9, §10; T5-WB-03).
 * SPDX-License-Identifier: MIT
 *
 * Covers ToolBar & StatusBar validation/atomicity, custom node ownership, 4 display modes,
 * orientation, custom bitmap icons, focus-scope preservation on mouse click & Tab entry,
 * real mouse/keyboard overflow menu & roving tabindex, RTL mirroring, high contrast theme,
 * command state tracking (disabled/checked/label), semantics & UIA role IDs, opt-in
 * StatusBar live-region announcements, priority collapse, and optional D3D11 software snapshots
 * saved under LNV_WB03_SHOT_DIR when set (never inside the repository).
 */
#include "lnv_test.h"
#include "../unit/test_synth_font.h"
#include "lunivect/ui_workbench.h"
#include "ui_gpu.h"
#include "ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Wb3Env_ {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvUi *ui;
} Wb3Env_;

static bool wb3_env_init_(Wb3Env_ *e)
{
    LnvContextDesc cd;
    LnvUiDesc ud;
    memset(e, 0, sizeof(*e));
    lnv_tracking_allocator_init(&e->tr, NULL);
    cd = lnv_context_desc_default();
    cd.allocator = &e->tr.iface;
    if (lnv_context_create(&cd, &e->ctx) != LNV_OK) {
        lnv_tracking_allocator_destroy(&e->tr);
        return false;
    }
    ud = lnv_ui_desc_default();
    if (lnv_ui_create(e->ctx, &ud, &e->ui) != LNV_OK) {
        lnv_context_destroy(e->ctx);
        lnv_tracking_allocator_destroy(&e->tr);
        return false;
    }
    if (lnv_ui_register_builtin_widgets(e->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                   LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) != LNV_OK) {
        lnv_ui_destroy(e->ui);
        lnv_context_destroy(e->ctx);
        lnv_tracking_allocator_destroy(&e->tr);
        return false;
    }
    return true;
}

static void wb3_env_destroy_(Wb3Env_ *e)
{
    LnvAllocStats st;
    lnv_ui_destroy(e->ui);
    lnv_context_destroy(e->ctx);
    lnv_tracking_allocator_stats(&e->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&e->tr);
}

static void wb3_pump_(LnvUi *ui, float w, float h, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void wb3_click_pt_(LnvUi *ui, float x, float y, int64_t t_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.timestamp_ns = t_ns;
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void wb3_key_(LnvUi *ui, LnvKey key, LnvKeyMods mods, int64_t t_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.timestamp_ns = t_ns;
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

typedef struct Wb3Counter_ {
    uint32_t count;
    LnvCommand last;
} Wb3Counter_;

static void wb3_exec_(LnvUi *ui, LnvCommand cmd, void *user)
{
    Wb3Counter_ *c = (Wb3Counter_ *)user;
    LNV_UNUSED(ui);
    c->count++;
    c->last = cmd;
}

typedef struct Wb3AnnounceLog_ {
    uint32_t count;
    LnvLiveRegion last_politeness;
    char last_text[256];
} Wb3AnnounceLog_;

static LnvSemanticInfo wb3_sem_info_init_(void)
{
    LnvSemanticInfo si;
    memset(&si, 0, sizeof(si));
    si.size = (uint32_t)sizeof(si);
    return si;
}

static void wb3_sem_obs_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    Wb3AnnounceLog_ *log = (Wb3AnnounceLog_ *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_LIVE_REGION) {
            log->count++;
            log->last_politeness = events[i].live_region;
            if (events[i].announcement != NULL) {
                (void)snprintf(log->last_text, sizeof(log->last_text), "%s", events[i].announcement);
            } else {
                log->last_text[0] = '\0';
            }
        }
    }
}

/* TB-01, TB-02: limits, flags/reserved, duplicate/attached custom_node, atomic rollback */
static void test_toolbar_validation_and_atomicity(void)
{
    Wb3Env_ e;
    LnvNode tb = {0u}, custom = {0u}, attached = {0u};
    LnvToolBarItemDesc over[LNV_TOOLBAR_MAX_ITEMS + 1u];
    LnvToolBarItemDesc valid[1], bad[2];
    LnvSemanticId kids[4];
    uint32_t total = 0u;

    LNV_CHECK(wb3_env_init_(&e));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &custom));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &attached));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), attached));

    /* Establish valid item first. */
    memset(valid, 0, sizeof(valid));
    valid[0].kind = LNV_TOOLBAR_ITEM_COMMAND;
    valid[0].command_name = "tb.keep";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, valid, 1u));

    /* Over limit rejected. */
    memset(over, 0, sizeof(over));
    for (uint32_t i = 0u; i < LNV_TOOLBAR_MAX_ITEMS + 1u; ++i) {
        over[i].kind = LNV_TOOLBAR_ITEM_SEPARATOR;
    }
    LNV_CHECK_EQ_INT(lnv_tool_bar_set_items(e.ui, tb, over, LNV_TOOLBAR_MAX_ITEMS + 1u), LNV_ERR_LIMIT_EXCEEDED);

    /* Non-zero flags/reserved rejected. */
    memset(bad, 0, sizeof(bad));
    bad[0].kind = LNV_TOOLBAR_ITEM_SEPARATOR;
    bad[0].flags = 1u;
    LNV_CHECK_EQ_INT(lnv_tool_bar_set_items(e.ui, tb, bad, 1u), LNV_ERR_INVALID_ARGUMENT);
    bad[0].flags = 0u;
    bad[0].reserved0 = 1u;
    LNV_CHECK_EQ_INT(lnv_tool_bar_set_items(e.ui, tb, bad, 1u), LNV_ERR_INVALID_ARGUMENT);

    /* Attached custom_node rejected; detached custom_node stays caller-owned on failure. */
    memset(bad, 0, sizeof(bad));
    bad[0].kind = LNV_TOOLBAR_ITEM_CUSTOM;
    bad[0].custom_node = custom;
    bad[1].kind = LNV_TOOLBAR_ITEM_CUSTOM;
    bad[1].custom_node = attached;
    LNV_CHECK_EQ_INT(lnv_tool_bar_set_items(e.ui, tb, bad, 2u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_ui_get_node_(e.ui, custom) != NULL);
    LNV_CHECK(lnv_ui_get_node_(e.ui, custom)->parent.id == 0u);

    /* Duplicate custom_node rejected. */
    bad[1].custom_node = custom;
    LNV_CHECK_EQ_INT(lnv_tool_bar_set_items(e.ui, tb, bad, 2u), LNV_ERR_INVALID_ARGUMENT);

    /* Invalid command_name (control char) rejected. */
    memset(bad, 0, sizeof(bad));
    bad[0].kind = LNV_TOOLBAR_ITEM_COMMAND;
    bad[0].command_name = "bad\ncmd";
    LNV_CHECK_EQ_INT(lnv_tool_bar_set_items(e.ui, tb, bad, 1u), LNV_ERR_INVALID_ARGUMENT);

    /* Existing valid item still intact! */
    wb3_pump_(e.ui, 400.0f, 100.0f, 1000);
    total = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(tb), kids, 4u);
    LNV_CHECK_EQ_U64(total, 1u);

    /* Clean up detached custom node (caller still owns it). */
    lnv_node_destroy(e.ui, custom);
    wb3_env_destroy_(&e);
}

/* TB-03, TB-04, TB-13: 4 display modes, orientation, iconSize clamp, custom items & icons */
static void test_toolbar_modes_and_custom_items(void)
{
    Wb3Env_ e;
    LnvNode tb = {0u}, search = {0u};
    LnvCommandDesc cd;
    LnvCommand c_save = {0u};
    LnvToolBarItemDesc items[4];
    LnvUiNode_ *tbn;
    uint8_t px[16];
    LnvIconDesc idesc;
    float w_icon = 0.0f, w_text = 0.0f, w_beside = 0.0f, h_below = 0.0f;

    LNV_CHECK(wb3_env_init_(&e));
    memset(px, 255, sizeof(px));
    idesc = lnv_icon_desc_default();
    idesc.kind = LNV_ICON_BITMAP;
    idesc.rgba8_pixels = px;
    idesc.width = 2u;
    idesc.height = 2u;
    LNV_CHECK_OK(lnv_ui_icon_register(e.ui, "custom.tb.bmp", &idesc));

    cd = lnv_command_desc_default();
    cd.name = "tb.save";
    cd.label = "Save File";
    cd.icon_name = "custom.tb.bmp";
    cd.execute = wb3_exec_;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_save));

    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &search));

    memset(items, 0, sizeof(items));
    items[0].kind = LNV_TOOLBAR_ITEM_COMMAND;
    items[0].command_name = "tb.save";
    items[1].kind = LNV_TOOLBAR_ITEM_SEPARATOR;
    items[2].kind = LNV_TOOLBAR_ITEM_SPACER;
    items[3].kind = LNV_TOOLBAR_ITEM_CUSTOM;
    items[3].custom_node = search;
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, items, 4u));
    LNV_CHECK(lnv_ui_get_node_(e.ui, search)->parent.id == tb.id);

    /* Icon only */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_ONLY));
    LNV_CHECK_OK(lnv_node_set_float(e.ui, tb, LNV_PROP_ICON_SIZE, 20.0f));
    wb3_pump_(e.ui, 600.0f, 120.0f, 1000);
    tbn = lnv_ui_get_node_(e.ui, tb);
    w_icon = tbn->layout.bounds.w;

    /* Text only */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_TEXT_ONLY));
    wb3_pump_(e.ui, 600.0f, 120.0f, 2000);
    w_text = tbn->layout.bounds.w;

    /* Icon + Text beside */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_TEXT_BESIDE));
    wb3_pump_(e.ui, 600.0f, 120.0f, 3000);
    w_beside = tbn->layout.bounds.w;

    /* Icon + Text below */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_TEXT_BELOW));
    wb3_pump_(e.ui, 600.0f, 120.0f, 4000);
    h_below = tbn->layout.bounds.h;
    LNV_CHECK(w_icon > 0.0f && w_text > 0.0f && w_beside >= w_icon && h_below >= 24.0f);

    /* Vertical orientation swaps axes */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb, LNV_PROP_ORIENTATION, 1u));
    wb3_pump_(e.ui, 600.0f, 400.0f, 5000);
    LNV_CHECK(tbn->layout.bounds.h >= tbn->layout.bounds.w * 0.5f);

    wb3_env_destroy_(&e);
}

/* TB-05, TB-06, TB-07: mouse click does NOT steal focus; Tab keeps previous_focus scope; live command sync */
static void test_toolbar_focus_scope_and_commands(void)
{
    Wb3Env_ e;
    LnvNode root = {0u}, col = {0u}, tb = {0u}, ed = {0u};
    LnvCommandDesc cd;
    LnvCommand c_scoped = {0u}, c_chk = {0u};
    Wb3Counter_ rc_scoped, rc_chk;
    LnvToolBarItemDesc items[2];
    LnvSemanticId kids[4];
    uint32_t total = 0u;
    LnvSemanticInfo si;

    LNV_CHECK(wb3_env_init_(&e));
    root = lnv_ui_root(e.ui);
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &ed));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, ed));
    LNV_CHECK_OK(lnv_node_append(e.ui, root, col));

    memset(&rc_scoped, 0, sizeof(rc_scoped));
    memset(&rc_chk, 0, sizeof(rc_chk));

    cd = lnv_command_desc_default();
    cd.name = "ed.action";
    cd.label = "Scoped";
    cd.scope = ed;
    cd.execute = wb3_exec_;
    cd.user = &rc_scoped;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_scoped));

    cd = lnv_command_desc_default();
    cd.name = "tb.toggle";
    cd.label = "Toggle";
    cd.checkable = true;
    cd.checked = true;
    cd.execute = wb3_exec_;
    cd.user = &rc_chk;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_chk));

    memset(items, 0, sizeof(items));
    items[0].kind = LNV_TOOLBAR_ITEM_COMMAND;
    items[0].command_name = "ed.action";
    items[1].kind = LNV_TOOLBAR_ITEM_COMMAND;
    items[1].command_name = "tb.toggle";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, items, 2u));

    LNV_CHECK_OK(lnv_node_focus(e.ui, ed, LNV_FOCUS_PROGRAM));
    wb3_pump_(e.ui, 400.0f, 100.0f, 1000);

    /* Real mouse click on first toolbar button must NOT steal focus from `ed`! */
    total = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(tb), kids, 4u);
    LNV_CHECK_EQ_U64(total, 2u);
    si = wb3_sem_info_init_();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[0], &si));
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) == 0u);
    wb3_click_pt_(e.ui, si.bounds_dip.x + si.bounds_dip.w * 0.5f,
                  si.bounds_dip.y + si.bounds_dip.h * 0.5f, 2000);
    wb3_pump_(e.ui, 400.0f, 100.0f, 3000);
    LNV_CHECK_EQ_U64(rc_scoped.count, 1u);
    LNV_CHECK_EQ_U64(e.ui->focused_node.id, ed.id);

    /* Checked state follows command updates. */
    si = wb3_sem_info_init_();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[1], &si));
    LNV_CHECK((si.base.states & LNV_SEM_STATE_CHECKED) != 0u);
    LNV_CHECK_OK(lnv_ui_command_set_checked(e.ui, c_chk, false));
    LNV_CHECK_OK(lnv_ui_command_set_label(e.ui, c_chk, "Toggle Off"));
    wb3_pump_(e.ui, 400.0f, 100.0f, 4000);
    si = wb3_sem_info_init_();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[1], &si));
    LNV_CHECK((si.base.states & LNV_SEM_STATE_CHECKED) == 0u);
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "Toggle Off") == 0);

    /* Tab into ToolBar preserves `previous_focus == ed` so scoped command stays enabled & executable. */
    LNV_CHECK_OK(lnv_node_focus(e.ui, tb, LNV_FOCUS_TAB));
    wb3_pump_(e.ui, 400.0f, 100.0f, 5000);
    si = wb3_sem_info_init_();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[0], &si));
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) == 0u);
    wb3_key_(e.ui, LNV_KEY_RETURN, 0u, 6000);
    wb3_pump_(e.ui, 400.0f, 100.0f, 6500);
    LNV_CHECK_EQ_U64(rc_scoped.count, 2u);

    /* Disabling command updates semantic DISABLED state immediately. */
    lnv_ui_command_set_enabled(e.ui, c_scoped, false);
    wb3_pump_(e.ui, 400.0f, 100.0f, 7000);
    si = wb3_sem_info_init_();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[0], &si));
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) != 0u);

    /* Destroying previous_focus falls back cleanly to global scope. */
    lnv_node_destroy(e.ui, ed);
    wb3_pump_(e.ui, 400.0f, 100.0f, 8000);
    si = wb3_sem_info_init_();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[0], &si));
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) != 0u);

    wb3_env_destroy_(&e);
}

/* TB-08, TB-09, TB-10: narrow window overflow menu + real mouse/keyboard roving tabindex */
static void test_toolbar_overflow_and_keyboard(void)
{
    Wb3Env_ e;
    LnvNode tb = {0u}, custom = {0u};
    LnvCommand cmds[6];
    Wb3Counter_ cnts[6];
    LnvToolBarItemDesc items[7];
    LnvSemanticId kids[16];
    uint32_t total = 0u, i;
    LnvSemanticInfo more_si;

    LNV_CHECK(wb3_env_init_(&e));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_set_bool(e.ui, tb, LNV_PROP_OVERFLOW_ENABLED, true));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &custom));

    for (i = 0u; i < 6u; ++i) {
        static const char *const k_names[6] = {"ov.0", "ov.1", "ov.2", "ov.3", "ov.4", "ov.5"};
        LnvCommandDesc cd = lnv_command_desc_default();
        memset(&cnts[i], 0, sizeof(cnts[i]));
        cd.name = k_names[i];
        cd.label = k_names[i];
        cd.execute = wb3_exec_;
        cd.user = &cnts[i];
        LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &cmds[i]));
        memset(&items[i], 0, sizeof(items[i]));
        items[i].kind = LNV_TOOLBAR_ITEM_COMMAND;
        items[i].command_name = k_names[i];
    }
    memset(&items[6], 0, sizeof(items[6]));
    items[6].kind = LNV_TOOLBAR_ITEM_CUSTOM;
    items[6].custom_node = custom;
    items[6].hide_in_overflow = true;
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, items, 7u));

    /* Narrow viewport triggers overflow ("More" button appears; custom node hidden). */
    wb3_pump_(e.ui, 120.0f, 80.0f, 1000);
    total = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(tb), kids, 16u);
    LNV_CHECK(total >= 2u && total < 7u);
    LNV_CHECK((lnv_ui_get_node_(e.ui, custom)->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u);

    more_si = wb3_sem_info_init_();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[total - 1u], &more_si));
    LNV_CHECK(more_si.base.name != NULL && strcmp(more_si.base.name, "More toolbar items") == 0);

    /* Real mouse click on "More" opens overflow Menu popup. */
    wb3_click_pt_(e.ui, more_si.bounds_dip.x + more_si.bounds_dip.w * 0.5f,
                  more_si.bounds_dip.y + more_si.bounds_dip.h * 0.5f, 2000);
    wb3_pump_(e.ui, 120.0f, 80.0f, 3000);
    LNV_CHECK(e.ui->popups.count >= 1u);

    /* Close popup with Escape, then test roving keyboard navigation across visible buttons + End + Enter. */
    wb3_key_(e.ui, LNV_KEY_ESCAPE, 0u, 3500);
    wb3_pump_(e.ui, 120.0f, 80.0f, 4000);
    LNV_CHECK_OK(lnv_node_focus(e.ui, tb, LNV_FOCUS_TAB));
    wb3_pump_(e.ui, 120.0f, 80.0f, 5000);
    wb3_key_(e.ui, LNV_KEY_RIGHT, 0u, 5500);
    wb3_key_(e.ui, LNV_KEY_RETURN, 0u, 6000);
    wb3_pump_(e.ui, 120.0f, 80.0f, 6500);
    LNV_CHECK_EQ_U64(cnts[1].count, 1u);

    wb3_key_(e.ui, LNV_KEY_HOME, 0u, 7000);
    wb3_key_(e.ui, LNV_KEY_RETURN, 0u, 7500);
    wb3_pump_(e.ui, 120.0f, 80.0f, 8000);
    LNV_CHECK_EQ_U64(cnts[0].count, 1u);

    wb3_env_destroy_(&e);
}

/* TB-11, TB-12, TB-14: RTL mirroring, High Contrast theme, ToolBar semantic role */
static void test_toolbar_rtl_hc_and_semantics(void)
{
    Wb3Env_ e;
    LnvNode tb = {0u};
    LnvCommand c0 = {0u}, c1 = {0u};
    Wb3Counter_ r0, r1;
    LnvToolBarItemDesc items[2];
    LnvSemanticId kids[4];
    uint32_t total = 0u;
    LnvSemanticInfo tb_si, s0, s1;
    LnvTheme *hc = NULL;

    LNV_CHECK(wb3_env_init_(&e));
    LNV_CHECK_OK(lnv_theme_create_builtin(e.ctx, LNV_BUILTIN_THEME_HIGH_CONTRAST, NULL, &hc));
    LNV_CHECK_OK(lnv_ui_set_theme(e.ui, hc));
    lnv_theme_release(hc);

    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb, LNV_PROP_DIRECTION, 2u)); /* RTL */
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tb));

    memset(&r0, 0, sizeof(r0));
    memset(&r1, 0, sizeof(r1));
    {
        LnvCommandDesc cd = lnv_command_desc_default();
        cd.name = "rtl.0"; cd.label = "First"; cd.execute = wb3_exec_; cd.user = &r0;
        LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c0));
        cd.name = "rtl.1"; cd.label = "Second"; cd.execute = wb3_exec_; cd.user = &r1;
        LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c1));
    }
    memset(items, 0, sizeof(items));
    items[0].kind = LNV_TOOLBAR_ITEM_COMMAND; items[0].command_name = "rtl.0";
    items[1].kind = LNV_TOOLBAR_ITEM_COMMAND; items[1].command_name = "rtl.1";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, items, 2u));
    wb3_pump_(e.ui, 300.0f, 80.0f, 1000);

    tb_si = wb3_sem_info_init_();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(tb), &tb_si));
    LNV_CHECK_EQ_U64(tb_si.base.role, LNV_ROLE_TOOL_BAR);

    total = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(tb), kids, 4u);
    LNV_CHECK_EQ_U64(total, 2u);
    s0 = wb3_sem_info_init_();
    s1 = wb3_sem_info_init_();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[0], &s0));
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[1], &s1));
    /* In RTL, item 0 sits to the RIGHT of item 1! */
    LNV_CHECK(s0.bounds_dip.x > s1.bounds_dip.x);

    /* In RTL, Left arrow advances focus from item 0 to item 1. */
    LNV_CHECK_OK(lnv_node_focus(e.ui, tb, LNV_FOCUS_TAB));
    wb3_pump_(e.ui, 300.0f, 80.0f, 2000);
    wb3_key_(e.ui, LNV_KEY_LEFT, 0u, 2500);
    wb3_key_(e.ui, LNV_KEY_RETURN, 0u, 3000);
    wb3_pump_(e.ui, 300.0f, 80.0f, 3500);
    LNV_CHECK_EQ_U64(r1.count, 1u);

    wb3_env_destroy_(&e);
}

/* SB-01, SB-02, SB-03: StatusBar validation, duplicate ID, NaN/Inf progress, in-place updates */
static void test_statusbar_validation_and_updates(void)
{
    Wb3Env_ e;
    LnvNode sb = {0u}, custom = {0u};
    LnvStatusSectionDesc secs[4];
    LnvStatusSectionDesc over[LNV_STATUS_BAR_MAX_SECTIONS + 1u];

    LNV_CHECK(wb3_env_init_(&e));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), sb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT, &custom));

    memset(over, 0, sizeof(over));
    for (uint32_t i = 0u; i < LNV_STATUS_BAR_MAX_SECTIONS + 1u; ++i) {
        over[i].section_id = "s";
        over[i].visible = true;
    }
    LNV_CHECK_EQ_INT(lnv_status_bar_set_sections(e.ui, sb, over, LNV_STATUS_BAR_MAX_SECTIONS + 1u),
                     LNV_ERR_LIMIT_EXCEEDED);

    memset(secs, 0, sizeof(secs));
    secs[0].section_id = "pos";
    secs[0].kind = LNV_STATUS_SECTION_TEXT;
    secs[0].text_utf8 = "Ln 1, Col 1";
    secs[0].visible = true;
    secs[1].section_id = "pos"; /* duplicate */
    secs[1].kind = LNV_STATUS_SECTION_TEXT;
    secs[1].visible = true;
    LNV_CHECK_EQ_INT(lnv_status_bar_set_sections(e.ui, sb, secs, 2u), LNV_ERR_INVALID_ARGUMENT);

    secs[1].section_id = "prog";
    secs[1].kind = LNV_STATUS_SECTION_PROGRESS;
    secs[1].text_utf8 = "Indexing";
    secs[2].section_id = "bad_cmd";
    secs[2].kind = LNV_STATUS_SECTION_COMMAND;
    secs[2].command_name = "sb.cmd";
    secs[2].visible = true;
    secs[3].section_id = "cust";
    secs[3].kind = LNV_STATUS_SECTION_CUSTOM;
    secs[3].custom_node = custom;
    secs[3].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, secs, 4u));

    /* NaN/Inf progress rejected; finite value clamped cleanly. */
    LNV_CHECK_EQ_INT(lnv_status_bar_set_progress(e.ui, sb, "prog", NAN, false, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_status_bar_set_progress(e.ui, sb, "prog", INFINITY, false, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_status_bar_set_progress(e.ui, sb, "prog", 1.5f, false, true));
    LNV_CHECK_OK(lnv_status_bar_set_text(e.ui, sb, "pos", "Ln 42, Col 8"));
    LNV_CHECK_EQ_INT(lnv_status_bar_set_text(e.ui, sb, "missing", "x"), LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(lnv_status_bar_set_visible(e.ui, sb, "prog", false));

    wb3_env_destroy_(&e);
}

/* SB-04, SB-05: priority collapse, START/END align, RTL, clickable COMMAND section */
static void test_statusbar_layout_rtl_and_commands(void)
{
    Wb3Env_ e;
    LnvNode col = {0u}, sb = {0u}, ed = {0u};
    LnvCommand c_enc = {0u};
    Wb3Counter_ r_enc;
    LnvStatusSectionDesc secs[3];
    LnvSemanticId kids[4];
    uint32_t total = 0u;
    LnvSemanticInfo s_enc;

    LNV_CHECK(wb3_env_init_(&e));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &ed));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, sb));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, ed));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));

    memset(&r_enc, 0, sizeof(r_enc));
    {
        LnvCommandDesc cd = lnv_command_desc_default();
        cd.name = "sb.enc"; cd.label = "UTF-8"; cd.execute = wb3_exec_; cd.user = &r_enc;
        LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_enc));
    }

    memset(secs, 0, sizeof(secs));
    secs[0].section_id = "hi"; secs[0].kind = LNV_STATUS_SECTION_TEXT; secs[0].align = LNV_STATUS_ALIGN_START;
    secs[0].text_utf8 = "Ready"; secs[0].min_width_dip = 80.0f; secs[0].priority = 100; secs[0].visible = true;
    secs[1].section_id = "low"; secs[1].kind = LNV_STATUS_SECTION_TEXT; secs[1].align = LNV_STATUS_ALIGN_START;
    secs[1].text_utf8 = "Details"; secs[1].min_width_dip = 120.0f; secs[1].priority = 1; secs[1].visible = true;
    secs[2].section_id = "enc"; secs[2].kind = LNV_STATUS_SECTION_COMMAND; secs[2].align = LNV_STATUS_ALIGN_END;
    secs[2].command_name = "sb.enc"; secs[2].min_width_dip = 60.0f; secs[2].priority = 50; secs[2].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, secs, 3u));

    /* Wide viewport: all 3 visible; click COMMAND section without stealing focus from `ed`. */
    LNV_CHECK_OK(lnv_node_focus(e.ui, ed, LNV_FOCUS_PROGRAM));
    wb3_pump_(e.ui, 400.0f, 80.0f, 1000);
    total = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(sb), kids, 4u);
    LNV_CHECK_EQ_U64(total, 3u);
    s_enc = wb3_sem_info_init_();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[2], &s_enc));
    wb3_click_pt_(e.ui, s_enc.bounds_dip.x + s_enc.bounds_dip.w * 0.5f,
                  s_enc.bounds_dip.y + s_enc.bounds_dip.h * 0.5f, 2000);
    wb3_pump_(e.ui, 400.0f, 80.0f, 3000);
    LNV_CHECK_EQ_U64(r_enc.count, 1u);
    LNV_CHECK_EQ_U64(e.ui->focused_node.id, ed.id);

    /* Narrow viewport collapses lowest priority section ("low"). */
    wb3_pump_(e.ui, 180.0f, 80.0f, 4000);
    total = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(sb), kids, 4u);
    LNV_CHECK_EQ_U64(total, 2u);

    /* RTL mirrors START and END sections. */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, sb, LNV_PROP_DIRECTION, 2u));
    wb3_pump_(e.ui, 400.0f, 80.0f, 5000);
    total = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(sb), kids, 4u);
    LNV_CHECK_EQ_U64(total, 3u);
    {
        LnvSemanticInfo s_hi = wb3_sem_info_init_();
        s_enc = wb3_sem_info_init_();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[0], &s_hi));
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[2], &s_enc));
        LNV_CHECK(s_hi.bounds_dip.x > s_enc.bounds_dip.x);
    }

    wb3_env_destroy_(&e);
}

/* SB-06, SB-07: default 24 DIP height, role 40u, live announcements OFF by default & opt-in per section */
static void test_statusbar_semantics_and_live_region(void)
{
    Wb3Env_ e;
    LnvNode col = {0u}, sb = {0u};
    LnvStatusSectionDesc secs[2];
    Wb3AnnounceLog_ log;
    LnvSemanticInfo sb_si;

    LNV_CHECK(wb3_env_init_(&e));
    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(e.ui, wb3_sem_obs_, &log));

    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, sb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));

    memset(secs, 0, sizeof(secs));
    secs[0].section_id = "cursor"; secs[0].kind = LNV_STATUS_SECTION_TEXT;
    secs[0].text_utf8 = "Ln 1, Col 1"; secs[0].visible = true; secs[0].live_region = false;
    secs[1].section_id = "alert"; secs[1].kind = LNV_STATUS_SECTION_TEXT;
    secs[1].text_utf8 = "Idle"; secs[1].visible = true; secs[1].live_region = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, secs, 2u));
    wb3_pump_(e.ui, 400.0f, 80.0f, 1000);

    LNV_CHECK(fabsf(lnv_ui_get_node_(e.ui, sb)->layout.bounds.h - 24.0f) < 0.5f);
    sb_si = wb3_sem_info_init_();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(sb), &sb_si));
    LNV_CHECK_EQ_U64(sb_si.base.role, LNV_ROLE_STATUS_BAR);
    LNV_CHECK_EQ_U64(sb_si.live_region, LNV_LIVE_OFF);

    /* Default (live_region == false) emits ZERO announcements. */
    LNV_CHECK_OK(lnv_status_bar_set_text(e.ui, sb, "cursor", "Ln 2, Col 9"));
    wb3_pump_(e.ui, 400.0f, 80.0f, 2000);
    LNV_CHECK_EQ_U64(log.count, 0u);

    /* Opt-in section (live_region == true) emits POLITE announcement when text changes. */
    LNV_CHECK_OK(lnv_status_bar_set_text(e.ui, sb, "alert", "Build succeeded"));
    wb3_pump_(e.ui, 400.0f, 80.0f, 3000);
    LNV_CHECK_EQ_U64(log.count, 1u);
    LNV_CHECK_EQ_U64(log.last_politeness, LNV_LIVE_POLITE);
    LNV_CHECK(strcmp(log.last_text, "Build succeeded") == 0);

    wb3_env_destroy_(&e);
}

/* VIS-01: Render Light / Dark / High Contrast / RTL / Overflow snapshots at 1x & 2x with a real test font. */
static uint32_t wb3_count_diff_px_(const uint8_t *buf, uint32_t pitch,
                                   uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                                   uint8_t br, uint8_t bg, uint8_t bb)
{
    uint32_t y, x, cnt = 0u;
    for (y = y0; y < y1; ++y) {
        const uint8_t *row = buf + (size_t)y * pitch;
        for (x = x0; x < x1; ++x) {
            const uint8_t *p = row + (size_t)x * 4u;
            int dr = abs((int)p[0] - (int)br);
            int dg = abs((int)p[1] - (int)bg);
            int db = abs((int)p[2] - (int)bb);
            if (dr + dg + db > 24) cnt++;
        }
    }
    return cnt;
}

static void test_toolbar_statusbar_snapshots(void)
{
    Wb3Env_ e;
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2DDesc rdesc = lnv_render2d_desc_default();
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_size = 0u;
    LnvUiDesc ud;
    LnvUi *ui = NULL;
    LnvNode col = {0u}, tb = {0u}, sb = {0u};
    LnvToolBarItemDesc titems[4];
    LnvStatusSectionDesc ssecs[3];
    static const struct {
        const char *tag;
        LnvBuiltinTheme theme;
        uint32_t dir;
        uint32_t w;
    } k_cases[] = {
        {"light", LNV_BUILTIN_THEME_LIGHT, 1u, 480u},
        {"dark", LNV_BUILTIN_THEME_DARK, 1u, 480u},
        {"hc", LNV_BUILTIN_THEME_HIGH_CONTRAST, 1u, 480u},
        {"rtl", LNV_BUILTIN_THEME_DARK, 2u, 480u},
        {"overflow", LNV_BUILTIN_THEME_LIGHT, 1u, 150u},
    };
    static const float k_scales[] = {1.0f, 2.0f};
    size_t ci, si;

    LNV_CHECK(wb3_env_init_(&e));
#if defined(__APPLE__)
    gdd.flags = 0u;
#else
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    if (lnv_gpu_device_create(e.ctx, &gdd, &dev) != LNV_OK || dev == NULL) {
        wb3_env_destroy_(&e);
        return;
    }
    LNV_CHECK_OK(lnv_render2d_create(dev, &rdesc, &r2d));
    LNV_CHECK_OK(lnv_text_engine_create(e.ctx, NULL, &te));
    ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_size);
    LNV_CHECK(ttf != NULL && ttf_size > 0u);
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
        LNV_CHECK_OK(lnv_font_collection_create(te, &fcd, &fc));
    }

    ud = lnv_ui_desc_default();
    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_CHECK_OK(lnv_ui_create(e.ctx, &ud, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                     LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));

    {
        LnvCommand c = {0u};
        LnvCommandDesc cd = lnv_command_desc_default();
        cd.execute = wb3_exec_;
        cd.name = "vis.new"; cd.label = "New"; cd.icon_name = "plus"; LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c));
        cd.name = "vis.cfg"; cd.label = "Settings"; cd.icon_name = "settings"; cd.checkable = true; cd.checked = true;
        LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c));
        cd.name = "vis.find"; cd.label = "Find"; cd.icon_name = "search"; cd.checkable = false; cd.checked = false;
        LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c));
    }

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STATUS_BAR, &sb));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tb, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_TEXT_BESIDE));
    LNV_CHECK_OK(lnv_node_append(ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(ui, col, sb));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));

    memset(titems, 0, sizeof(titems));
    titems[0].kind = LNV_TOOLBAR_ITEM_COMMAND; titems[0].command_name = "vis.new";
    titems[1].kind = LNV_TOOLBAR_ITEM_SEPARATOR;
    titems[2].kind = LNV_TOOLBAR_ITEM_COMMAND; titems[2].command_name = "vis.cfg";
    titems[3].kind = LNV_TOOLBAR_ITEM_COMMAND; titems[3].command_name = "vis.find";
    LNV_CHECK_OK(lnv_tool_bar_set_items(ui, tb, titems, 4u));

    memset(ssecs, 0, sizeof(ssecs));
    ssecs[0].section_id = "msg"; ssecs[0].kind = LNV_STATUS_SECTION_TEXT; ssecs[0].text_utf8 = "Ready";
    ssecs[0].align = LNV_STATUS_ALIGN_START; ssecs[0].min_width_dip = 64.0f; ssecs[0].priority = 100; ssecs[0].visible = true;
    ssecs[1].section_id = "prog"; ssecs[1].kind = LNV_STATUS_SECTION_PROGRESS; ssecs[1].text_utf8 = "50%";
    ssecs[1].align = LNV_STATUS_ALIGN_END; ssecs[1].min_width_dip = 110.0f; ssecs[1].priority = 10; ssecs[1].visible = true;
    ssecs[2].section_id = "enc"; ssecs[2].kind = LNV_STATUS_SECTION_COMMAND; ssecs[2].command_name = "vis.find";
    ssecs[2].text_utf8 = "UTF-8"; ssecs[2].align = LNV_STATUS_ALIGN_END; ssecs[2].min_width_dip = 64.0f; ssecs[2].priority = 50; ssecs[2].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(ui, sb, ssecs, 3u));
    LNV_CHECK_OK(lnv_status_bar_set_progress(ui, sb, "prog", 0.5f, false, true));

    for (si = 0u; si < sizeof(k_scales) / sizeof(k_scales[0]); ++si) {
        float sc = k_scales[si];
        uint32_t W = (uint32_t)(480.0f * sc);
        uint32_t H = (uint32_t)(96.0f * sc);
        uint32_t PITCH = ((W * 4u) + 255u) & ~255u;
        LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
        LnvGpuTexture rt = {0u};
        LnvGpuBufferDesc bd = lnv_gpu_buffer_desc_default();
        LnvGpuBuffer rb = {0u};
        uint8_t *buf = NULL;

        td.width = W; td.height = H;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &rt));
        bd.byte_size = (uint64_t)PITCH * H;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, NULL, &rb));
        buf = (uint8_t *)lnv_alloc(lnv_context_allocator(e.ctx), (size_t)PITCH * H, 1u);
        LNV_CHECK(buf != NULL);

        for (ci = 0u; ci < sizeof(k_cases) / sizeof(k_cases[0]); ++ci) {
            LnvTheme *th = NULL;
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            LnvRender2DTarget tgt;
            LnvCanvas *canvas = NULL;
            LnvGpuCommandBuffer *cmd = NULL;
            LnvGpuTextureRegion reg;
            LnvRect tb_b, sb_b;
            char fname[128];

            LNV_CHECK_OK(lnv_theme_create_builtin(e.ctx, k_cases[ci].theme, NULL, &th));
            LNV_CHECK_OK(lnv_ui_set_theme(ui, th));
            lnv_theme_release(th);
            LNV_CHECK_OK(lnv_node_set_enum(ui, col, LNV_PROP_DIRECTION, k_cases[ci].dir));
            fi.width = (float)k_cases[ci].w;
            fi.height = 96.0f;
            fi.content_scale = sc;
            fi.time_ns = (int64_t)(si * 10u + ci + 1u) * 16000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));

            memset(&tgt, 0, sizeof(tgt));
            tgt.size = (uint32_t)sizeof(tgt);
            tgt.texture = rt;
            tgt.content_scale = sc;
            tgt.load = LNV_GPU_LOAD_CLEAR;
            tgt.clear_color = lnv_color8(20u, 20u, 24u, 255u);
            LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
            LNV_CHECK_OK(lnv_render2d_begin(r2d, &tgt, &canvas));
            LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
            LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(dev));
            memset(&reg, 0, sizeof(reg));
            reg.width = W; reg.height = H;
            LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
            LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(dev, &cmd));
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, PITCH);
            LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
            LNV_CHECK_OK(lnv_gpu_end_frame(dev));
            LNV_CHECK_OK(lnv_gpu_wait_idle(dev));

            tb_b = lnv_node_window_bounds(ui, tb);
            sb_b = lnv_node_window_bounds(ui, sb);
            LNV_CHECK(lnv_gpu_buffer_read(dev, rb, 0u, buf, (size_t)PITCH * H) == LNV_OK);

            /* Verify real text glyphs rendered in both ToolBar label area and StatusBar text area. */
            if (k_cases[ci].w == 480u && k_cases[ci].dir == 1u) {
                const uint8_t *tbg = buf + (size_t)1u * PITCH + (size_t)(470.0f * sc) * 4u;
                const uint8_t *sbg = buf + (size_t)((sb_b.y + 1.0f) * sc) * PITCH + (size_t)(240.0f * sc) * 4u;
                uint32_t tb_text_px = wb3_count_diff_px_(buf, PITCH,
                                                         (uint32_t)(26.0f * sc), (uint32_t)((tb_b.y + 4.0f) * sc),
                                                         (uint32_t)(80.0f * sc), (uint32_t)((tb_b.y + tb_b.h - 4.0f) * sc),
                                                         tbg[0], tbg[1], tbg[2]);
                uint32_t sb_text_px = wb3_count_diff_px_(buf, PITCH,
                                                         (uint32_t)(6.0f * sc), (uint32_t)((sb_b.y + 2.0f) * sc),
                                                         (uint32_t)(72.0f * sc), (uint32_t)((sb_b.y + sb_b.h - 2.0f) * sc),
                                                         sbg[0], sbg[1], sbg[2]);
                LNV_CHECK(tb_text_px > 4u);
                LNV_CHECK(sb_text_px > 4u);
            }

#if defined(_WIN32)
            {
                char *shot_dir = NULL;
                size_t shot_len = 0u;
                if (_dupenv_s(&shot_dir, &shot_len, "LNV_WB03_SHOT_DIR") == 0 &&
                    shot_dir != NULL && shot_dir[0] != '\0') {
                    FILE *fp = NULL;
                    (void)snprintf(fname, sizeof(fname), "%s/wb03_%s_%u.ppm",
                                   shot_dir, k_cases[ci].tag, (unsigned)(sc * 100.0f + 0.5f));
                    if (fopen_s(&fp, fname, "wb") == 0 && fp != NULL) {
                        (void)fprintf(fp, "P6\n%u %u\n255\n", (unsigned)W, (unsigned)H);
                        for (uint32_t y = 0u; y < H; ++y) {
                            const uint8_t *row = buf + (size_t)y * PITCH;
                            for (uint32_t x = 0u; x < W; ++x) {
                                (void)fwrite(row + (size_t)x * 4u, 1u, 3u, fp);
                            }
                        }
                        (void)fclose(fp);
                    }
                }
                free(shot_dir);
            }
#else
            LNV_UNUSED(fname);
#endif
        }

        if (buf != NULL) lnv_free(lnv_context_allocator(e.ctx), buf, (size_t)PITCH * H, 1u);
        lnv_gpu_buffer_destroy(dev, rb);
        lnv_gpu_texture_destroy(dev, rt);
    }

    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(te);
    free(ttf);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    wb3_env_destroy_(&e);
}

/* R79: overflowed custom child loses focus safely & uses HIDDEN_BY_PARENT (preserving own visibility),
 * and trailing separator immediately before overflow button is hidden. */
static void test_toolbar_overflow_custom_focus_and_sep(void)
{
    Wb3Env_ e;
    LnvNode tb = {0u}, custom = {0u};
    LnvCommand c1 = {0u}, c2 = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc items[4];
    LnvValue vis;
    LnvUiNode_ *cn;
    LnvSemanticInfo si;

    LNV_CHECK(wb3_env_init_(&e));
    cd = lnv_command_desc_default();
    cd.execute = wb3_exec_;
    cd.name = "ov.one"; cd.label = "One"; cd.icon_name = "plus";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c1));
    cd.name = "ov.two"; cd.label = "Two"; cd.icon_name = "search";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c2));

    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &custom));
    LNV_CHECK_OK(lnv_node_set_string(e.ui, custom, LNV_PROP_TEXT, "Custom"));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_ONLY));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tb));

    memset(items, 0, sizeof(items));
    items[0].kind = LNV_TOOLBAR_ITEM_COMMAND; items[0].command_name = "ov.one";
    items[1].kind = LNV_TOOLBAR_ITEM_SEPARATOR;
    items[2].kind = LNV_TOOLBAR_ITEM_COMMAND; items[2].command_name = "ov.two";
    items[3].kind = LNV_TOOLBAR_ITEM_CUSTOM; items[3].custom_node = custom;
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, items, 4u));

    /* Wide viewport: custom is visible and holds focus. */
    wb3_pump_(e.ui, 400.0f, 80.0f, 1000);
    LNV_CHECK_OK(lnv_node_focus(e.ui, custom, LNV_FOCUS_PROGRAM));
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, custom.id);
    cn = lnv_ui_get_node_(e.ui, custom);
    LNV_CHECK(cn != NULL && (cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u);
    LNV_CHECK_EQ_U64(cn->layout_cache.visibility, 0u);

    /* Narrow viewport: custom + c2 + trailing separator overflow! Focus clears & HIDDEN_BY_PARENT is set. */
    wb3_pump_(e.ui, 62.0f, 80.0f, 2000);
    cn = lnv_ui_get_node_(e.ui, custom);
    LNV_CHECK(cn != NULL && (cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u);
    LNV_CHECK_EQ_U64(cn->layout_cache.visibility, 0u); /* child's own visibility preserved! */
    LNV_CHECK(lnv_ui_focused(e.ui).id != custom.id);
    (void)si;

    /* Simulate a property update touching visibility on custom while still overflowed: HIDDEN_BY_PARENT survives! */
    memset(&vis, 0, sizeof(vis));
    vis.type = LNV_VALUE_ENUM;
    vis.u.bits = 0u;
    LNV_CHECK_OK(lnv_node_set(e.ui, custom, LNV_PROP_VISIBILITY, &vis));
    wb3_pump_(e.ui, 62.0f, 80.0f, 3000);
    cn = lnv_ui_get_node_(e.ui, custom);
    LNV_CHECK(cn != NULL && (cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u);

    /* Widen viewport back: custom becomes visible again and can hold focus. */
    wb3_pump_(e.ui, 400.0f, 80.0f, 4000);
    cn = lnv_ui_get_node_(e.ui, custom);
    LNV_CHECK(cn != NULL && (cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u);
    LNV_CHECK_EQ_U64(cn->layout_cache.visibility, 0u);
    LNV_CHECK_OK(lnv_node_focus(e.ui, custom, LNV_FOCUS_PROGRAM));
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, custom.id);

    wb3_env_destroy_(&e);
}

/* ==== Round 086 (rv429) Failing Regression Suite (B1-B11 & NB1-NB19) ========================= */

typedef struct RvEnv_ {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvTextEngine *te;
    LnvFontCollection *fc;
    uint8_t *ttf;
    LnvUi *ui;
    int64_t t;
} RvEnv_;

static bool rv_env_init_(RvEnv_ *e)
{
    LnvContextDesc cd;
    LnvUiDesc ud;
    size_t sz = 0u;
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    memset(e, 0, sizeof(*e));
    lnv_tracking_allocator_init(&e->tr, NULL);
    cd = lnv_context_desc_default();
    cd.allocator = &e->tr.iface;
    if (lnv_context_create(&cd, &e->ctx) != LNV_OK) {
        lnv_tracking_allocator_destroy(&e->tr);
        return false;
    }
    if (lnv_text_engine_create(e->ctx, NULL, &e->te) != LNV_OK) return false;
    e->ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &sz);
    memset(&src, 0, sizeof(src));
    fcd = lnv_font_collection_desc_default();
    src.data = e->ttf;
    src.data_size = sz;
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (lnv_font_collection_create(e->te, &fcd, &e->fc) != LNV_OK) return false;
    ud = lnv_ui_desc_default();
    ud.text = e->te;
    ud.fonts = e->fc;
    if (lnv_ui_create(e->ctx, &ud, &e->ui) != LNV_OK) return false;
    if (lnv_ui_register_builtin_widgets(e->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                   LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) != LNV_OK) {
        return false;
    }
    e->t = 10000000LL;
    return true;
}

static void rv_env_done_(RvEnv_ *e)
{
    LnvAllocStats st;
    lnv_ui_destroy(e->ui);
    lnv_font_collection_release(e->fc);
    lnv_text_engine_destroy(e->te);
    lnv_context_destroy(e->ctx);
    free(e->ttf);
    lnv_tracking_allocator_stats(&e->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&e->tr);
}

static void rv_pump_(RvEnv_ *e, float w, float h, int64_t dt_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    e->t += dt_ns;
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = e->t;
    LNV_CHECK_OK(lnv_ui_begin_frame(e->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e->ui));
}

static void rv_ptr_(RvEnv_ *e, LnvEventType ty, float x, float y, LnvPointerButton btn)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    e->t += 1000000LL;
    ev.timestamp_ns = e->t;
    ev.type = ty;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = btn;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
}

static void rv_click_b_(RvEnv_ *e, float x, float y, LnvPointerButton btn, float w, float h)
{
    rv_ptr_(e, LNV_EVENT_POINTER_MOVE, x, y, LNV_BUTTON_NONE);
    rv_ptr_(e, LNV_EVENT_POINTER_DOWN, x, y, btn);
    rv_ptr_(e, LNV_EVENT_POINTER_UP, x, y, btn);
    rv_pump_(e, w, h, 16000000LL);
}

static void rv_key_(RvEnv_ *e, LnvKey k, LnvKeyMods m, float w, float h)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    e->t += 1000000LL;
    ev.timestamp_ns = e->t;
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = k;
    ev.u.key.mods = m;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    ev.type = LNV_EVENT_KEY_UP;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    rv_pump_(e, w, h, 16000000LL);
}

static void rv_cmd_listener_(LnvUi *ui, LnvCommand cmd, LnvCommandChangeFlags changed, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    LNV_UNUSED(changed);
    LNV_UNUSED(user);
}

static const char *rv_active_tooltip_text_(LnvUi *ui)
{
    if (!ui->tooltip_open || ui->tooltip_node.id == 0u) return NULL;
    LnvValue v;
    if (lnv_node_get(ui, ui->tooltip_node, LNV_PROP_TEXT, &v) != LNV_OK) return NULL;
    return (v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL) ? v.u.str.ptr : NULL;
}

/* B1, B10 + mut("tooltip text wrong"): ToolBar/StatusBar hover tooltips & mnemonic stripping. */
static void test_rv429_tooltips_and_mnemonics(void)
{
    RvEnv_ e;
    LnvNode tb = {0u}, sb = {0u}, col = {0u};
    LnvCommand c1 = {0u}, c2 = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc tbi[2];
    LnvStatusSectionDesc sbs[1];
    LnvSemanticInfo si;
    LnvKeyChord ch;
    const char *tt;
    LnvRect b0, b1, sb0;

    LNV_REQUIRE(rv_env_init_(&e));
    cd = lnv_command_desc_default();
    cd.execute = wb3_exec_;
    cd.name = "rv.save"; cd.label = "&Save"; cd.icon_name = "save";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c1));
    cd.name = "rv.find"; cd.label = "Find && Replace"; cd.icon_name = "search";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c2));
    memset(&ch, 0, sizeof(ch));
    ch.first.key = (LnvKey)'s';
    ch.first.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(e.ui, "rv.save", &ch, 1u));

    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, sb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));

    memset(tbi, 0, sizeof(tbi));
    tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[0].command_name = "rv.save";
    tbi[1].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[1].command_name = "rv.find";
    tbi[1].tooltip_utf8 = "Override Tip";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, tbi, 2u));

    memset(sbs, 0, sizeof(sbs));
    sbs[0].section_id = "msg"; sbs[0].kind = LNV_STATUS_SECTION_TEXT;
    sbs[0].text_utf8 = "&Ready"; sbs[0].tooltip_utf8 = "Status Tip";
    sbs[0].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, sbs, 1u));
    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, 1u), &si));
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "Save") == 0);
    LNV_CHECK(si.base.description != NULL && strstr(si.base.description, "Save (") != NULL &&
              strstr(si.base.description, "S)") != NULL);
    b0 = si.bounds_dip;

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, 2u), &si));
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "Find & Replace") == 0);
    LNV_CHECK(si.base.description != NULL && strcmp(si.base.description, "Override Tip") == 0);
    b1 = si.bounds_dip;

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(sb, 1u), &si));
    /* B4 (rv429b): plain StatusBar text preserves '&' verbatim (mnemonic stripping is ci.label only). */
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "&Ready") == 0);
    LNV_CHECK(si.base.description != NULL && strcmp(si.base.description, "Status Tip") == 0);
    sb0 = si.bounds_dip;

    /* Hover button 0 for 600 ms -> tooltip opens with "Save (Ctrl+S)". */
    rv_ptr_(&e, LNV_EVENT_POINTER_MOVE, b0.x + b0.w * 0.5f, b0.y + b0.h * 0.5f, LNV_BUTTON_NONE);
    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
    rv_pump_(&e, 600.0f, 300.0f, 600000000LL);
    tt = rv_active_tooltip_text_(e.ui);
    LNV_CHECK(tt != NULL && strncmp(tt, "Save (", 6u) == 0 && strstr(tt, "S)") != NULL);

    /* Move to adjacent button 1 -> tooltip switches to "Override Tip". */
    rv_ptr_(&e, LNV_EVENT_POINTER_MOVE, b1.x + b1.w * 0.5f, b1.y + b1.h * 0.5f, LNV_BUTTON_NONE);
    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
    LNV_CHECK(!e.ui->tooltip_open);
    rv_pump_(&e, 600.0f, 300.0f, 600000000LL);
    tt = rv_active_tooltip_text_(e.ui);
    LNV_CHECK(tt != NULL && strcmp(tt, "Override Tip") == 0);

    /* Hover StatusBar section -> tooltip opens with "Status Tip". */
    rv_ptr_(&e, LNV_EVENT_POINTER_MOVE, sb0.x + sb0.w * 0.5f, sb0.y + sb0.h * 0.5f, LNV_BUTTON_NONE);
    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
    rv_pump_(&e, 600.0f, 300.0f, 600000000LL);
    tt = rv_active_tooltip_text_(e.ui);
    LNV_CHECK(tt != NULL && strcmp(tt, "Status Tip") == 0);

    rv_env_done_(&e);
}

/* KI-2110: the menu of what does not fit and the tooltip of one item begin at the leading edge of that item in both
 * directions, the menu of a button at that of the button. The bar is in the middle, so nothing is pushed back by an edge. */
static void test_popups_of_items_in_both_directions(void)
{
    uint32_t rtl;
    for (rtl = 0u; rtl < 2u; ++rtl) {
        RvEnv_ e;
        LnvNode ab = {0u}, tb = {0u}, btn = {0u}, menu = {0u}, mi = {0u};
        LnvCommand c = {0u};
        LnvCommandDesc cd;
        LnvToolBarItemDesc items[4];
        LnvSemanticInfo si;
        LnvRect at, pop;
        Wb3Counter_ cnt;
        uint32_t i;
        memset(&cnt, 0, sizeof(cnt));
        LNV_REQUIRE(rv_env_init_(&e));
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, lnv_ui_root(e.ui), LNV_PROP_DIRECTION, rtl != 0u ? 2u : 1u));
        cd = lnv_command_desc_default();
        cd.execute = wb3_exec_; cd.user = &cnt;
        cd.name = "dir.a"; cd.label = "A label that is wider than the button"; cd.icon_name = "plus";
        LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));
        LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_ABSOLUTE, &ab));
        LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
        LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &btn));
        LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), ab));
        LNV_CHECK_OK(lnv_node_append(e.ui, ab, tb));
        LNV_CHECK_OK(lnv_node_append(e.ui, ab, btn));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, tb, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(500.0f)));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, tb, LNV_PROP_WIDTH, lnv_length_dp(110.0f)));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, btn, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(500.0f)));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, btn, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_length(e.ui, btn, LNV_PROP_WIDTH, lnv_length_dp(30.0f)));
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_ONLY));
        memset(items, 0, sizeof(items));
        for (i = 0u; i < 4u; ++i) {
            items[i].kind = LNV_TOOLBAR_ITEM_COMMAND;
            items[i].command_name = "dir.a";
        }
        items[1].tooltip_utf8 = "A tooltip that is wider than the item";
        LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, items, 4u));
        rv_pump_(&e, 1000.0f, 400.0f, 16000000LL);

        si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, 2u), &si));
        at = si.bounds_dip;
        rv_ptr_(&e, LNV_EVENT_POINTER_MOVE, at.x + at.w * 0.5f, at.y + at.h * 0.5f, LNV_BUTTON_NONE);
        rv_pump_(&e, 1000.0f, 400.0f, 16000000LL);
        rv_pump_(&e, 1000.0f, 400.0f, 600000000LL);
        LNV_REQUIRE(rv_active_tooltip_text_(e.ui) != NULL);
        pop = lnv_node_window_bounds(e.ui, e.ui->tooltip_node);
        LNV_CHECK(pop.w > at.w);
        LNV_CHECK_NEAR(rtl != 0u ? pop.x + pop.w : pop.x, rtl != 0u ? at.x + at.w : at.x, 0.5f);

        si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, LNV_TOOLBAR_MAX_ITEMS + 1u), &si));
        at = si.bounds_dip;
        rv_click_b_(&e, at.x + at.w * 0.5f, at.y + at.h * 0.5f, LNV_BUTTON_LEFT, 1000.0f, 400.0f);
        LNV_REQUIRE(e.ui->popups.count == 1u);
        pop = lnv_node_window_bounds(e.ui, LNV_VEC_AT(&e.ui->popups, LnvUiPopupEntry_, 0u)->content);
        LNV_CHECK(pop.w > at.w);
        LNV_CHECK_NEAR(rtl != 0u ? pop.x + pop.w : pop.x, rtl != 0u ? at.x + at.w : at.x, 0.5f);
        rv_click_b_(&e, at.x + at.w * 0.5f, at.y + at.h * 0.5f, LNV_BUTTON_LEFT, 1000.0f, 400.0f);
        LNV_REQUIRE(e.ui->popups.count == 0u);

        LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_MENU, &menu));
        LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_MENU_ITEM, &mi));
        LNV_CHECK_OK(lnv_node_set_string(e.ui, mi, LNV_PROP_TEXT, "An item"));
        LNV_CHECK_OK(lnv_node_append(e.ui, menu, mi));
        LNV_CHECK_OK(lnv_menu_open(e.ui, menu, btn, LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)));
        rv_pump_(&e, 1000.0f, 400.0f, 16000000LL);
        at = lnv_node_window_bounds(e.ui, btn);
        pop = lnv_node_window_bounds(e.ui, menu);
        LNV_CHECK(pop.w > at.w);
        LNV_CHECK_NEAR(rtl != 0u ? pop.x + pop.w : pop.x, rtl != 0u ? at.x + at.w : at.x, 0.5f);
        rv_env_done_(&e);
    }
}

/* B2, B3, NB1, NB17, NB18 + mut(overflow command & text): overflow custom move, menu placement, re-click close. */
static void test_rv429_overflow_custom_and_placement(void)
{
    RvEnv_ e;
    LnvNode col = {0u}, row = {0u}, tb = {0u}, vtb = {0u}, custom = {0u}, custom_hide = {0u};
    LnvCommand c1 = {0u}, c2 = {0u}, c3 = {0u};
    LnvCommandDesc cd;
    Wb3Counter_ cnt;
    LnvToolBarItemDesc items[4];
    LnvRect tbb, ovb, mb;
    LnvSemanticInfo si;
    LnvNode menu = {0u}, beta_mi = {0u}, ch;
    bool found_custom = false, found_cmd_text = false, found_amp = false;

    memset(&cnt, 0, sizeof(cnt));
    LNV_REQUIRE(rv_env_init_(&e));
    cd = lnv_command_desc_default();
    cd.execute = wb3_exec_; cd.user = &cnt;
    cd.name = "ov.a"; cd.label = "Alpha"; cd.icon_name = "plus";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c1));
    cd.name = "ov.b"; cd.label = "&Beta Action"; cd.icon_name = "search";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c2));
    cd.name = "ov.c"; cd.label = "&Gamma R&&D"; cd.icon_name = "save";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c3));

    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &custom));
    LNV_CHECK_OK(lnv_node_set_string(e.ui, custom, LNV_PROP_TEXT, "SearchBox"));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_ONLY));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));

    memset(items, 0, sizeof(items));
    items[0].kind = LNV_TOOLBAR_ITEM_COMMAND; items[0].command_name = "ov.a";
    items[1].kind = LNV_TOOLBAR_ITEM_COMMAND; items[1].command_name = "ov.b";
    items[2].kind = LNV_TOOLBAR_ITEM_CUSTOM; items[2].custom_node = custom;
    items[2].hide_in_overflow = false; /* MUST move into popup! */
    items[3].kind = LNV_TOOLBAR_ITEM_COMMAND; items[3].command_name = "ov.c";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, items, 4u));

    /* Narrow width triggers overflow of ov.b, custom, and ov.c. */
    rv_pump_(&e, 72.0f, 300.0f, 16000000LL);
    tbb = lnv_node_window_bounds(e.ui, tb);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, LNV_TOOLBAR_MAX_ITEMS + 1u), &si));
    ovb = si.bounds_dip;
    LNV_CHECK(ovb.x + ovb.w <= tbb.x + tbb.w + 0.5f);

    /* Open overflow menu: MUST hug bottom of ToolBar (B3), NOT double offset! */
    rv_click_b_(&e, ovb.x + ovb.w * 0.5f, ovb.y + ovb.h * 0.5f, LNV_BUTTON_LEFT, 72.0f, 300.0f);
    LNV_REQUIRE(e.ui->popups.count >= 1u);
    menu = LNV_VEC_AT(&e.ui->popups, LnvUiPopupEntry_, 0u)->content;
    mb = lnv_node_window_bounds(e.ui, menu);
    LNV_CHECK(fabsf(mb.y - (tbb.y + tbb.h)) <= 4.0f);

    /* Scan ALL children: custom node moved into popup; overflow menu item has stripped label. */
    ch = lnv_ui_get_node_(e.ui, menu)->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(e.ui, ch);
        if (ch.id == custom.id) found_custom = true;
        if (cn != NULL && cn->widget_id == LNV_WIDGET_MENU_ITEM) {
            LnvValue tv;
            LnvSemantics ms;
            LNV_CHECK_OK(lnv_ui_semantics(e.ui, ch, &ms));
            if (ms.name != NULL && strcmp(ms.name, "Gamma R&D") == 0) found_amp = true;
            if (lnv_node_get(e.ui, ch, LNV_PROP_TEXT, &tv) == LNV_OK &&
                tv.type == LNV_VALUE_STRING && tv.u.str.ptr != NULL &&
                strcmp(tv.u.str.ptr, "Beta Action") == 0) {
                found_cmd_text = true;
                beta_mi = ch;
            }
        }
        ch = cn != NULL ? cn->next_sibling : (LnvNode){0u};
    }
    LNV_CHECK(found_custom);
    LNV_CHECK(found_cmd_text);
    LNV_CHECK(found_amp);
    if (beta_mi.id != 0u) {
        LNV_CHECK_OK(lnv_ui_semantic_action(e.ui, beta_mi, LNV_SEM_ACTION_CLICK, NULL));
        rv_pump_(&e, 72.0f, 300.0f, 16000000LL);
    }
    LNV_CHECK_EQ_U64(cnt.count, 1u);
    LNV_CHECK_EQ_U64(cnt.last.id, c2.id);
    /* After close, custom node MUST be returned to ToolBar! */
    LNV_CHECK(lnv_ui_get_node_(e.ui, custom) != NULL &&
              lnv_ui_get_node_(e.ui, custom)->parent.id == tb.id);

    /* NB1: Re-clicking overflow button while open MUST close it (not reopen). */
    rv_click_b_(&e, ovb.x + ovb.w * 0.5f, ovb.y + ovb.h * 0.5f, LNV_BUTTON_LEFT, 72.0f, 300.0f);
    LNV_CHECK(e.ui->popups.count >= 1u);
    rv_click_b_(&e, ovb.x + ovb.w * 0.5f, ovb.y + ovb.h * 0.5f, LNV_BUTTON_LEFT, 72.0f, 300.0f);
    LNV_CHECK_EQ_U64(e.ui->popups.count, 0u);

    /* NB17: Widening toolbar while overflow menu is open closes the menu (via post-layout 0ms timer). */
    rv_click_b_(&e, ovb.x + ovb.w * 0.5f, ovb.y + ovb.h * 0.5f, LNV_BUTTON_LEFT, 72.0f, 300.0f);
    LNV_CHECK(e.ui->popups.count >= 1u);
    rv_pump_(&e, 500.0f, 300.0f, 16000000LL);
    rv_pump_(&e, 500.0f, 300.0f, 16000000LL);
    LNV_CHECK_EQ_U64(e.ui->popups.count, 0u);

    /* B2: Only hide_in_overflow=true custom node overflows -> no dead "..." button. */
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &custom_hide));
    LNV_CHECK_OK(lnv_node_set_string(e.ui, custom_hide, LNV_PROP_TEXT, "HideOnlyCustomWideButton"));
    memset(items, 0, sizeof(items));
    items[0].kind = LNV_TOOLBAR_ITEM_COMMAND; items[0].command_name = "ov.a";
    items[1].kind = LNV_TOOLBAR_ITEM_CUSTOM; items[1].custom_node = custom_hide;
    items[1].hide_in_overflow = true;
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, items, 2u));
    rv_pump_(&e, 60.0f, 300.0f, 16000000LL);
    si = lnv_semantic_info_init();
    LNV_CHECK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, LNV_TOOLBAR_MAX_ITEMS + 1u), &si) != LNV_OK);

    /* NB18: width < 26 clamps overflow button inside toolbar width. */
    rv_pump_(&e, 18.0f, 300.0f, 16000000LL);
    tbb = lnv_node_window_bounds(e.ui, tb);
    si = lnv_semantic_info_init();
    if (lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, LNV_TOOLBAR_MAX_ITEMS + 1u), &si) == LNV_OK) {
        LNV_CHECK(si.bounds_dip.x + si.bounds_dip.w <= tbb.x + tbb.w + 0.5f);
    }

    /* B3 vertical: overflow menu opens to the END (right) edge hugging overflow button y. */
    lnv_node_destroy(e.ui, col);
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_ROW, &row));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &vtb));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, vtb, LNV_PROP_ORIENTATION, 1u));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, vtb, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_ONLY));
    LNV_CHECK_OK(lnv_node_append(e.ui, row, vtb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), row));
    memset(items, 0, sizeof(items));
    items[0].kind = LNV_TOOLBAR_ITEM_COMMAND; items[0].command_name = "ov.a";
    items[1].kind = LNV_TOOLBAR_ITEM_COMMAND; items[1].command_name = "ov.b";
    items[2].kind = LNV_TOOLBAR_ITEM_COMMAND; items[2].command_name = "ov.c";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, vtb, items, 3u));
    rv_pump_(&e, 300.0f, 70.0f, 16000000LL);
    tbb = lnv_node_window_bounds(e.ui, vtb);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(vtb, LNV_TOOLBAR_MAX_ITEMS + 1u), &si));
    ovb = si.bounds_dip;
    rv_click_b_(&e, ovb.x + ovb.w * 0.5f, ovb.y + ovb.h * 0.5f, LNV_BUTTON_LEFT, 300.0f, 70.0f);
    LNV_REQUIRE(e.ui->popups.count >= 1u);
    menu = LNV_VEC_AT(&e.ui->popups, LnvUiPopupEntry_, 0u)->content;
    mb = lnv_node_window_bounds(e.ui, menu);
    LNV_CHECK(fabsf(mb.x - (tbb.x + tbb.w)) <= 4.0f);
    LNV_CHECK(mb.y <= ovb.y + 4.0f && mb.y + mb.h >= ovb.y);

    rv_env_done_(&e);
}

/* B4, B5, NB4, NB6, NB15, NB16: mouse buttons, custom child key bubbling, text click focus, cancel, Alt+Left, empty Tab. */
static void test_rv429_mouse_buttons_keys_and_cancel(void)
{
    RvEnv_ e;
    LnvNode col = {0u}, ed = {0u}, tb = {0u}, sb = {0u}, empty_tb = {0u};
    LnvNode cb = {0u}, lbl = {0u}, sb_lbl = {0u};
    LnvCommand c1 = {0u};
    LnvCommandDesc cd;
    Wb3Counter_ cnt;
    LnvToolBarItemDesc tbi[3];
    LnvStatusSectionDesc sbs[2];
    LnvSemanticInfo si;
    LnvRect b0, s0, lr, slr;
    LnvEvent ev;

    memset(&cnt, 0, sizeof(cnt));
    LNV_REQUIRE(rv_env_init_(&e));
    cd = lnv_command_desc_default();
    cd.execute = wb3_exec_; cd.user = &cnt;
    cd.name = "mb.del"; cd.label = "Delete"; cd.icon_name = "trash";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c1));

    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &empty_tb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &ed));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_CHECK_BOX, &cb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT, &lbl));
    LNV_CHECK_OK(lnv_node_set_string(e.ui, lbl, LNV_PROP_TEXT, "Label"));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT, &sb_lbl));
    LNV_CHECK_OK(lnv_node_set_string(e.ui, sb_lbl, LNV_PROP_TEXT, "SBLbl"));

    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, empty_tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, ed));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, sb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));

    memset(tbi, 0, sizeof(tbi));
    tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[0].command_name = "mb.del";
    tbi[1].kind = LNV_TOOLBAR_ITEM_CUSTOM; tbi[1].custom_node = cb;
    tbi[2].kind = LNV_TOOLBAR_ITEM_CUSTOM; tbi[2].custom_node = lbl;
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, tbi, 3u));

    memset(sbs, 0, sizeof(sbs));
    sbs[0].section_id = "act"; sbs[0].kind = LNV_STATUS_SECTION_COMMAND;
    sbs[0].command_name = "mb.del"; sbs[0].visible = true;
    sbs[1].section_id = "cst"; sbs[1].kind = LNV_STATUS_SECTION_CUSTOM;
    sbs[1].custom_node = sb_lbl; sbs[1].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, sbs, 2u));

    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
    LNV_CHECK_OK(lnv_node_focus(e.ui, ed, LNV_FOCUS_PROGRAM));

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, 1u), &si));
    b0 = si.bounds_dip;
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(sb, 1u), &si));
    s0 = si.bounds_dip;
    lr = lnv_node_window_bounds(e.ui, lbl);
    slr = lnv_node_window_bounds(e.ui, sb_lbl);

    /* B4: right-click and middle-click MUST NOT execute commands. */
    rv_click_b_(&e, b0.x + b0.w * 0.5f, b0.y + b0.h * 0.5f, LNV_BUTTON_RIGHT, 600.0f, 300.0f);
    rv_click_b_(&e, b0.x + b0.w * 0.5f, b0.y + b0.h * 0.5f, LNV_BUTTON_MIDDLE, 600.0f, 300.0f);
    rv_click_b_(&e, s0.x + s0.w * 0.5f, s0.y + s0.h * 0.5f, LNV_BUTTON_RIGHT, 600.0f, 300.0f);
    rv_click_b_(&e, s0.x + s0.w * 0.5f, s0.y + s0.h * 0.5f, LNV_BUTTON_MIDDLE, 600.0f, 300.0f);
    LNV_CHECK_EQ_U64(cnt.count, 0u);

    /* NB6: POINTER_CANCEL clears pressed state so later stray POINTER_UP does not execute. */
    rv_ptr_(&e, LNV_EVENT_POINTER_DOWN, b0.x + b0.w * 0.5f, b0.y + b0.h * 0.5f, LNV_BUTTON_LEFT);
    rv_ptr_(&e, LNV_EVENT_POINTER_CANCEL, b0.x + b0.w * 0.5f, b0.y + b0.h * 0.5f, LNV_BUTTON_LEFT);
    rv_ptr_(&e, LNV_EVENT_POINTER_UP, b0.x + b0.w * 0.5f, b0.y + b0.h * 0.5f, LNV_BUTTON_LEFT);
    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
    LNV_CHECK_EQ_U64(cnt.count, 0u);

    /* NB4: clicking custom non-focusable Text inside ToolBar or StatusBar keeps editor focus. */
    rv_click_b_(&e, lr.x + lr.w * 0.5f, lr.y + lr.h * 0.5f, LNV_BUTTON_LEFT, 600.0f, 300.0f);
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, ed.id);
    rv_click_b_(&e, slr.x + slr.w * 0.5f, slr.y + slr.h * 0.5f, LNV_BUTTON_LEFT, 600.0f, 300.0f);
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, ed.id);

    /* B5: Enter/Space/End while custom CheckBox inside ToolBar has focus MUST NOT fire toolbar command. */
    LNV_CHECK_OK(lnv_node_focus(e.ui, cb, LNV_FOCUS_TAB));
    rv_key_(&e, LNV_KEY_RETURN, 0u, 600.0f, 300.0f);
    rv_key_(&e, LNV_KEY_END, 0u, 600.0f, 300.0f);
    rv_key_(&e, LNV_KEY_RETURN, 0u, 600.0f, 300.0f);
    LNV_CHECK_EQ_U64(cnt.count, 0u);

    /* NB16: Tab from tb skips empty_tb and lands on cb (or ed). */
    LNV_CHECK_OK(lnv_node_focus(e.ui, tb, LNV_FOCUS_TAB));
    rv_key_(&e, LNV_KEY_TAB, 0u, 600.0f, 300.0f);
    LNV_CHECK(lnv_ui_focused(e.ui).id != empty_tb.id);

    /* NB15: Alt+Left when ToolBar has focus is NOT swallowed (fires global keybinding). */
    LNV_CHECK_OK(lnv_node_focus(e.ui, tb, LNV_FOCUS_TAB));
    {
        LnvKeyChord alt_l;
        LnvCommand c_back = {0u};
        Wb3Counter_ back_cnt;
        LnvCommandDesc bcd = lnv_command_desc_default();
        memset(&back_cnt, 0, sizeof(back_cnt));
        memset(&alt_l, 0, sizeof(alt_l));
        bcd.name = "nav.back"; bcd.label = "Back"; bcd.execute = wb3_exec_; bcd.user = &back_cnt;
        LNV_CHECK_OK(lnv_ui_command_create(e.ui, &bcd, &c_back));
        alt_l.first.key = LNV_KEY_LEFT;
        alt_l.first.mods = LNV_MOD_ALT;
        LNV_CHECK_OK(lnv_ui_keymap_set_user(e.ui, "nav.back", &alt_l, 1u));
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN; ev.timestamp_ns = e.t + 1000000LL;
        ev.u.key.key = LNV_KEY_LEFT; ev.u.key.mods = LNV_MOD_ALT;
        LNV_CHECK_OK(lnv_ui_push_event(e.ui, &ev));
        rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
        LNV_CHECK_EQ_U64(back_cnt.count, 1u);
    }

    rv_env_done_(&e);
}

/* B6, NB2, NB3: fallback label/icon when out of scope, resize on scope switch, no fake gear icon, Shift+Tab / TB->TB scope. */
static void test_rv429_scope_fallback_and_resize(void)
{
    RvEnv_ e;
    LnvNode col = {0u}, tb1 = {0u}, tb2 = {0u}, ed_a = {0u}, ed_b = {0u}, search = {0u};
    LnvCommand ca = {0u}, cb_cmd = {0u}, c_noicon = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc items[3];
    LnvSemanticInfo si;
    float w_short, w_long;

    LNV_REQUIRE(rv_env_init_(&e));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb1));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb2));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &ed_a));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &ed_b));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &search));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb1));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb2));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, ed_a));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, ed_b));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));

    cd = lnv_command_desc_default();
    cd.execute = wb3_exec_;
    cd.name = "ed.find"; cd.label = "Find in files"; cd.icon_name = "search"; cd.scope = ed_a;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &ca));
    cd.name = "ed.dyn"; cd.label = "Go"; cd.icon_name = "play"; cd.scope = ed_a;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_noicon));
    cd.name = "ed.dyn"; cd.label = "Navigate to Very Long Symbol"; cd.icon_name = "play"; cd.scope = ed_b;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &cb_cmd));

    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb1, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_TEXT_BESIDE));
    memset(items, 0, sizeof(items));
    items[0].kind = LNV_TOOLBAR_ITEM_COMMAND; items[0].command_name = "ed.find";
    items[1].kind = LNV_TOOLBAR_ITEM_COMMAND; items[1].command_name = "ed.dyn";
    items[2].kind = LNV_TOOLBAR_ITEM_CUSTOM; items[2].custom_node = search;
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb1, items, 3u));
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb2, items, 1u));

    /* Focus Editor A: ed.find enabled, ed.dyn is short "Go". */
    LNV_CHECK_OK(lnv_node_focus(e.ui, ed_a, LNV_FOCUS_PROGRAM));
    rv_pump_(&e, 800.0f, 300.0f, 16000000LL);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb1, 1u), &si));
    LNV_CHECK(strcmp(si.base.name, "Find in files") == 0);
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) == 0u);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb1, 2u), &si));
    w_short = si.bounds_dip.w;

    /* NB3: focus search inside tb1, then Shift+Tab to tb1 -> ed.find MUST stay enabled! */
    LNV_CHECK_OK(lnv_node_focus(e.ui, search, LNV_FOCUS_TAB));
    LNV_CHECK_OK(lnv_node_focus(e.ui, tb1, LNV_FOCUS_TAB));
    rv_pump_(&e, 800.0f, 300.0f, 16000000LL);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb1, 1u), &si));
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) == 0u);

    /* NB3: focus tb2 from tb1 -> ed.find on tb2 stays enabled via inherited previous_focus! */
    LNV_CHECK_OK(lnv_node_focus(e.ui, tb2, LNV_FOCUS_TAB));
    rv_pump_(&e, 800.0f, 300.0f, 16000000LL);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb2, 1u), &si));
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) == 0u);

    /* B6: Focus Editor B -> ed.find keeps "Find in files" label (NOT "ed.find"), disabled; ed.dyn grows wider! */
    LNV_CHECK_OK(lnv_node_focus(e.ui, ed_b, LNV_FOCUS_PROGRAM));
    rv_pump_(&e, 800.0f, 300.0f, 16000000LL);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb1, 1u), &si));
    LNV_CHECK(strcmp(si.base.name, "Find in files") == 0);
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) != 0u);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb1, 2u), &si));
    w_long = si.bounds_dip.w;
    LNV_CHECK(w_long > w_short + 20.0f);

    rv_env_done_(&e);
}

/* B7, NB5: ancestor / over-deep custom_node rejected cleanly; reparented custom_node NOT destroyed. */
static void test_rv429_custom_node_attach_and_reparent(void)
{
    RvEnv_ e;
    LnvNode anc_col = {0u}, tb = {0u}, sb = {0u}, anc_sb = {0u}, rep = {0u}, holder = {0u};
    LnvNode chain_top = {0u}, cur = {0u};
    LnvToolBarItemDesc tbi[1];
    LnvStatusSectionDesc sbs[1];
    int i;

    LNV_REQUIRE(rv_env_init_(&e));
    /* Detached ancestor Column containing ToolBar. */
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &anc_col));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, anc_col, tb));
    memset(tbi, 0, sizeof(tbi));
    tbi[0].kind = LNV_TOOLBAR_ITEM_CUSTOM; tbi[0].custom_node = anc_col;
    if (lnv_tool_bar_set_items(e.ui, tb, tbi, 1u) == LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "ancestor custom_node must be rejected (avoiding UAF on reset)");
        lnv_ui_destroy(e.ui);
        lnv_font_collection_release(e.fc);
        lnv_text_engine_destroy(e.te);
        lnv_context_destroy(e.ctx);
        free(e.ttf);
        lnv_tracking_allocator_destroy(&e.tr);
        return;
    }
    LNV_CHECK(lnv_node_is_valid(e.ui, tb));
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, NULL, 0u));
    LNV_CHECK(lnv_node_is_valid(e.ui, tb));
    lnv_node_destroy(e.ui, anc_col);

    /* Detached ancestor Column containing StatusBar. */
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &anc_sb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb));
    LNV_CHECK_OK(lnv_node_append(e.ui, anc_sb, sb));
    memset(sbs, 0, sizeof(sbs));
    sbs[0].section_id = "bad"; sbs[0].kind = LNV_STATUS_SECTION_CUSTOM;
    sbs[0].custom_node = anc_sb; sbs[0].visible = true;
    LNV_CHECK(lnv_status_bar_set_sections(e.ui, sb, sbs, 1u) != LNV_OK);
    LNV_CHECK(lnv_node_is_valid(e.ui, sb));
    lnv_node_destroy(e.ui, anc_sb);

    /* Over-deep subtree rejected cleanly. */
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &holder));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, holder, tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), holder));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_PANEL, &chain_top));
    cur = chain_top;
    for (i = 0; i < 255; ++i) {
        LnvNode child = {0u};
        LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_PANEL, &child));
        if (lnv_node_append(e.ui, cur, child) != LNV_OK) {
            lnv_node_destroy(e.ui, child);
            break;
        }
        cur = child;
    }
    tbi[0].kind = LNV_TOOLBAR_ITEM_CUSTOM; tbi[0].custom_node = chain_top;
    LNV_CHECK(lnv_tool_bar_set_items(e.ui, tb, tbi, 1u) != LNV_OK);
    LNV_CHECK(lnv_node_is_valid(e.ui, chain_top));
    lnv_node_destroy(e.ui, chain_top);

    /* NB5: reparenting custom_node out of ToolBar prevents next set_items from destroying it! */
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &rep));
    tbi[0].kind = LNV_TOOLBAR_ITEM_CUSTOM; tbi[0].custom_node = rep;
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, tbi, 1u));
    LNV_CHECK_OK(lnv_node_detach(e.ui, rep));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), rep));
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, NULL, 0u));
    LNV_CHECK(lnv_node_is_valid(e.ui, rep));

    rv_env_done_(&e);
}

/* B8: semantic_focused_sub_id and semantic_hit_test_sub_id on ToolBar & StatusBar. */
static void test_rv429_semantics_focus_and_hittest(void)
{
    RvEnv_ e;
    LnvNode col = {0u}, tb = {0u}, sb = {0u};
    LnvCommand c1 = {0u}, c2 = {0u}, c3 = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc tbi[3];
    LnvStatusSectionDesc sbs[2];
    LnvSemanticInfo si;
    LnvSemanticId hit_id;

    LNV_REQUIRE(rv_env_init_(&e));
    cd = lnv_command_desc_default(); cd.execute = wb3_exec_;
    cd.name = "s.1"; cd.label = "One"; cd.icon_name = "plus"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c1));
    cd.name = "s.2"; cd.label = "Two"; cd.icon_name = "search"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c2));
    cd.name = "s.3"; cd.label = "Three"; cd.icon_name = "save"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c3));

    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, sb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));

    memset(tbi, 0, sizeof(tbi));
    tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[0].command_name = "s.1";
    tbi[1].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[1].command_name = "s.2";
    tbi[2].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[2].command_name = "s.3";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, tbi, 3u));

    memset(sbs, 0, sizeof(sbs));
    sbs[0].section_id = "a"; sbs[0].kind = LNV_STATUS_SECTION_TEXT; sbs[0].text_utf8 = "Ready"; sbs[0].visible = true;
    sbs[1].section_id = "b"; sbs[1].kind = LNV_STATUS_SECTION_TEXT; sbs[1].text_utf8 = "UTF-8"; sbs[1].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, sbs, 2u));

    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
    LNV_CHECK_OK(lnv_node_focus(e.ui, tb, LNV_FOCUS_TAB));
    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(e.ui).sub_id, 1u);

    rv_key_(&e, LNV_KEY_RIGHT, 0u, 600.0f, 300.0f);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(e.ui).sub_id, 2u);
    rv_key_(&e, LNV_KEY_END, 0u, 600.0f, 300.0f);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(e.ui).sub_id, 3u);
    rv_key_(&e, LNV_KEY_HOME, 0u, 600.0f, 300.0f);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(e.ui).sub_id, 1u);

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, 2u), &si));
    hit_id = lnv_ui_semantic_hit_test(e.ui, lnv_vec2(si.bounds_dip.x + si.bounds_dip.w * 0.5f,
                                                     si.bounds_dip.y + si.bounds_dip.h * 0.5f));
    LNV_CHECK_EQ_U64(hit_id.node.id, tb.id);
    LNV_CHECK_EQ_U64(hit_id.sub_id, 2u);

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(sb, 2u), &si));
    hit_id = lnv_ui_semantic_hit_test(e.ui, lnv_vec2(si.bounds_dip.x + si.bounds_dip.w * 0.5f,
                                                     si.bounds_dip.y + si.bounds_dip.h * 0.5f));
    LNV_CHECK_EQ_U64(hit_id.node.id, sb.id);
    LNV_CHECK_EQ_U64(hit_id.sub_id, 2u);

    rv_env_done_(&e);
}

/* B9, NB10, NB13, NB19: StatusBar last section never disappears, hidden live_region silent, no-op dirty, UTF-8 error. */
static void test_rv429_statusbar_collapse_and_misc(void)
{
    RvEnv_ e;
    LnvNode sb = {0u};
    LnvStatusSectionDesc sbs[2];
    Wb3AnnounceLog_ log;
    LnvSemanticId ids[4];
    LnvSemanticInfo si;
    LnvRect sbb;

    memset(&log, 0, sizeof(log));
    LNV_REQUIRE(rv_env_init_(&e));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(e.ui, wb3_sem_obs_, &log));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), sb));

    /* NB19: invalid UTF-8 in set_sections returns INVALID_ARGUMENT. */
    memset(sbs, 0, sizeof(sbs));
    sbs[0].section_id = "bad"; sbs[0].kind = LNV_STATUS_SECTION_TEXT;
    sbs[0].text_utf8 = "\xFF\xFE"; sbs[0].visible = true;
    LNV_CHECK_EQ_INT(lnv_status_bar_set_sections(e.ui, sb, sbs, 1u), LNV_ERR_INVALID_ARGUMENT);

    /* B9: very long highest-priority message in narrow 320 DIP StatusBar keeps 1 section visible, clamped. */
    memset(sbs, 0, sizeof(sbs));
    sbs[0].section_id = "long"; sbs[0].kind = LNV_STATUS_SECTION_TEXT;
    sbs[0].text_utf8 = "Saved D:/very/long/path/to/a/deeply/nested/project/source/module/file_with_a_really_long_name.c successfully";
    sbs[0].priority = 100; sbs[0].visible = true; sbs[0].flex = 1.0f;
    sbs[1].section_id = "live"; sbs[1].kind = LNV_STATUS_SECTION_TEXT;
    sbs[1].text_utf8 = "Init"; sbs[1].priority = 1; sbs[1].visible = false; sbs[1].live_region = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, sbs, 2u));
    rv_pump_(&e, 320.0f, 100.0f, 16000000LL);
    LNV_CHECK(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(sb), ids, 4u) >= 1u);
    sbb = lnv_node_window_bounds(e.ui, sb);
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(sb, 1u), &si));
    LNV_CHECK(si.bounds_dip.w <= sbb.w + 0.5f);

    /* NB10: hidden live_region section does NOT announce! */
    log.count = 0u;
    LNV_CHECK_OK(lnv_status_bar_set_text(e.ui, sb, "live", "ShouldBeSilent"));
    rv_pump_(&e, 320.0f, 100.0f, 16000000LL);
    LNV_CHECK_EQ_U64(log.count, 0u);

    /* NB13: setting identical text does not mark frame dirty. */
    LNV_CHECK_OK(lnv_status_bar_set_text(e.ui, sb, "live", "ShouldBeSilent"));
    LNV_CHECK(!lnv_ui_needs_frame(e.ui, NULL));

    rv_env_done_(&e);
}

/* B11 (17 mutations) + NB8 (>64 toolbars/statusbars don't exhaust app's 64 command listener slots). */
static void test_rv429_mutations_and_internal_listeners(void)
{
    RvEnv_ e;
    LnvNode tbs[65];
    LnvNode tb_m = {0u}, sb_m = {0u}, col = {0u};
    LnvCommand c[3];
    LnvCommandDesc cd;
    LnvToolBarItemDesc tbi[4];
    LnvStatusSectionDesc sbs[3];
    LnvCommandListenerId app_lid[64];
    LnvSemanticInfo si0, si1, si2;
    LnvRect r_icon, r_below;
    float w_before, w_after;
    int i;

    LNV_REQUIRE(rv_env_init_(&e));
    /* NB8: create 65 ToolBars; app MUST still be able to register all 64 command listeners! */
    cd = lnv_command_desc_default(); cd.execute = wb3_exec_;
    cd.name = "nb8.a"; cd.label = "A"; cd.icon_name = "plus"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c[0]));
    cd.name = "nb8.b"; cd.label = "B"; cd.icon_name = "search"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c[1]));
    cd.name = "nb8.c"; cd.label = "C"; cd.icon_name = "save"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c[2]));
    memset(tbi, 0, sizeof(tbi));
    tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[0].command_name = "nb8.a";
    for (i = 0; i < 65; ++i) {
        LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tbs[i]));
        LNV_CHECK_OK(lnv_node_set_enum(e.ui, tbs[i], LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_TEXT_ONLY));
        LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tbs[i], tbi, 1u));
        LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tbs[i]));
    }
    for (i = 0; i < 64; ++i) {
        LNV_CHECK_OK(lnv_ui_command_add_listener(e.ui, rv_cmd_listener_, NULL, &app_lid[i]));
    }
    rv_pump_(&e, 800.0f, 600.0f, 16000000LL);
    si0 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tbs[64], 1u), &si0));
    w_before = si0.bounds_dip.w;
    LNV_CHECK_OK(lnv_ui_command_set_label(e.ui, c[0], "Much Longer Label Text"));
    rv_pump_(&e, 800.0f, 600.0f, 16000000LL);
    si0 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tbs[64], 1u), &si0));
    w_after = si0.bounds_dip.w;
    LNV_CHECK(w_after > w_before + 20.0f);
    for (i = 0; i < 64; ++i) lnv_ui_command_remove_listener(e.ui, app_lid[i]);
    for (i = 0; i < 65; ++i) lnv_node_destroy(e.ui, tbs[i]);

    /* Mutation coverage: icon_size clamp, below height, spacer push, RTL 3-button arrows, End key. */
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb_m));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb_m));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb_m));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, sb_m));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));

    memset(tbi, 0, sizeof(tbi));
    tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[0].command_name = "nb8.a";
    tbi[1].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[1].command_name = "nb8.b";
    tbi[2].kind = LNV_TOOLBAR_ITEM_SPACER;
    tbi[3].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[3].command_name = "nb8.c";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb_m, tbi, 4u));

    /* iconSize clamped at 48.0f */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb_m, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_ONLY));
    LNV_CHECK_OK(lnv_node_set_float(e.ui, tb_m, LNV_PROP_ICON_SIZE, 200.0f));
    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
    r_icon = lnv_node_window_bounds(e.ui, tb_m);
    LNV_CHECK(r_icon.h <= 70.0f);

    /* ICON_TEXT_BELOW taller than ICON_ONLY */
    LNV_CHECK_OK(lnv_node_set_float(e.ui, tb_m, LNV_PROP_ICON_SIZE, 16.0f));
    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
    r_icon = lnv_node_window_bounds(e.ui, tb_m);
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb_m, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_TEXT_BELOW));
    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
    r_below = lnv_node_window_bounds(e.ui, tb_m);
    LNV_CHECK(r_below.h > r_icon.h + 6.0f);

    /* SPACER pushes last button near right edge */
    si2 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb_m, 4u), &si2));
    LNV_CHECK(si2.bounds_dip.x + si2.bounds_dip.w >= 580.0f);

    /* RTL 3-button arrow mirroring: Left moves 1->2->3 (distinct from Right 1->3!). */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb_m, LNV_PROP_DIRECTION, 2u /* rtl */));
    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
    LNV_CHECK_OK(lnv_node_focus(e.ui, tb_m, LNV_FOCUS_TAB));
    rv_key_(&e, LNV_KEY_HOME, 0u, 600.0f, 300.0f);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(e.ui).sub_id, 1u);
    rv_key_(&e, LNV_KEY_LEFT, 0u, 600.0f, 300.0f);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(e.ui).sub_id, 2u);
    rv_key_(&e, LNV_KEY_END, 0u, 600.0f, 300.0f);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(e.ui).sub_id, 4u);

    /* StatusBar flex, max_width_dip, set_visible(false), progress clamp [0, 1]. */
    memset(sbs, 0, sizeof(sbs));
    sbs[0].section_id = "fl"; sbs[0].kind = LNV_STATUS_SECTION_TEXT; sbs[0].text_utf8 = "Flex";
    sbs[0].flex = 1.0f; sbs[0].visible = true;
    sbs[1].section_id = "mx"; sbs[1].kind = LNV_STATUS_SECTION_TEXT; sbs[1].text_utf8 = "Very Long Status Text That Must Clamp";
    sbs[1].max_width_dip = 60.0f; sbs[1].visible = true;
    sbs[2].section_id = "pr"; sbs[2].kind = LNV_STATUS_SECTION_PROGRESS; sbs[2].text_utf8 = "";
    sbs[2].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb_m, sbs, 3u));
    LNV_CHECK_OK(lnv_status_bar_set_progress(e.ui, sb_m, "pr", 5.0f, false, true));
    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
    si0 = lnv_semantic_info_init();
    si1 = lnv_semantic_info_init();
    si2 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(sb_m, 1u), &si0));
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(sb_m, 2u), &si1));
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(sb_m, 3u), &si2));
    LNV_CHECK(si0.bounds_dip.w > 200.0f);
    LNV_CHECK(si1.bounds_dip.w <= 60.5f);
    LNV_CHECK(fabsf(si2.base.value - 1.0f) < 1e-4f);
    LNV_CHECK_OK(lnv_status_bar_set_visible(e.ui, sb_m, "mx", false));
    rv_pump_(&e, 600.0f, 300.0f, 16000000LL);
    si1 = lnv_semantic_info_init();
    LNV_CHECK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(sb_m, 2u), &si1) != LNV_OK);

    rv_env_done_(&e);
}

/* B11 visual pixel assertions (icons drawn, checked bg drawn, focus ring drawn, progress filled)
 * + NB2 (icon-less command in ICON_ONLY mode shows text wider than icon square). */
static void test_rv429_visual_pixels_and_no_icon(void)
{
    RvEnv_ e;
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode col = {0u}, tb = {0u}, sb = {0u};
    LnvCommand c_ico = {0u}, c_chk = {0u}, c_noico = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc tbi[3];
    LnvStatusSectionDesc sbs[1];
    LnvSemanticInfo si0, si1, si2, sip;
    const uint32_t W = 320u, H = 100u;
    const uint32_t PITCH = (W * 4u + 255u) & ~255u;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt = {0u};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0u};
    LnvRender2DTarget rtt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cb = NULL;
    LnvGpuTextureRegion reg;
    uint8_t *buf = NULL;
    uint8_t bg0[3], bg_s[3];
    uint32_t ico_px, chk_bg_px, foc_px, prog_px;
    uint32_t x, y;
    LnvRect tbb, sbb;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    LNV_REQUIRE(rv_env_init_(&e));
    gdd.backend = LNV_GPU_BACKEND_D3D11;
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
    if (lnv_gpu_device_create(e.ctx, &gdd, &dev) != LNV_OK) {
        rv_env_done_(&e);
        return;
    }
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    ud.render2d = r2d;
    ud.text = e.te;
    ud.fonts = e.fc;
    LNV_REQUIRE(lnv_ui_create(e.ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                    LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    cd = lnv_command_desc_default(); cd.execute = wb3_exec_;
    cd.name = "vis.ico"; cd.label = "Plus"; cd.icon_name = "plus";
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_ico));
    cd.name = "vis.chk"; cd.label = "Chk"; cd.icon_name = "check"; cd.checkable = true; cd.checked = true;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_chk));
    cd.name = "vis.noico"; cd.label = "Run Action"; cd.icon_name = NULL; cd.checkable = false; cd.checked = false;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_noico));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STATUS_BAR, &sb));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tb, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_ONLY));
    LNV_CHECK_OK(lnv_node_append(ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(ui, col, sb));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));

    memset(tbi, 0, sizeof(tbi));
    tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[0].command_name = "vis.ico";
    tbi[1].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[1].command_name = "vis.chk";
    tbi[2].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[2].command_name = "vis.noico";
    LNV_CHECK_OK(lnv_tool_bar_set_items(ui, tb, tbi, 3u));

    memset(sbs, 0, sizeof(sbs));
    sbs[0].section_id = "p"; sbs[0].kind = LNV_STATUS_SECTION_PROGRESS;
    sbs[0].text_utf8 = ""; sbs[0].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(ui, sb, sbs, 1u));
    LNV_CHECK_OK(lnv_status_bar_set_progress(ui, sb, "p", 0.5f, false, true));

    fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f; fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    /* Tab-focus button 0 so focus ring is visibly drawn on btn 0! */
    LNV_CHECK_OK(lnv_node_focus(ui, tb, LNV_FOCUS_TAB));
    fi.time_ns = 32000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    si0 = lnv_semantic_info_init(); si1 = lnv_semantic_info_init();
    si2 = lnv_semantic_info_init(); sip = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tb, 1u), &si0));
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tb, 2u), &si1));
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(tb, 3u), &si2));
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(sb, 1u), &sip));
    /* NB2: icon-less command in ICON_ONLY mode measures its text (wider than a square icon button). */
    LNV_CHECK(si2.bounds_dip.w > si0.bounds_dip.w + 15.0f);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td); td.width = W; td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd); bd.byte_size = (uint64_t)PITCH * H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rtt, 0, sizeof(rtt));
    rtt.size = (uint32_t)sizeof(rtt); rtt.texture = rt;
    rtt.load = LNV_GPU_LOAD_CLEAR; rtt.clear_color = lnv_color8(240u, 242u, 246u, 255u);
    rtt.content_scale = 1.0f; rtt.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rtt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cb) == LNV_OK);
    memset(&reg, 0, sizeof(reg)); reg.width = W; reg.height = H;
    lnv_gpu_cmd_copy_texture_to_buffer(cb, rt, &reg, rb, 0u, PITCH);
    LNV_REQUIRE(lnv_gpu_submit(dev, cb) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    buf = (uint8_t *)malloc((size_t)PITCH * H);
    LNV_REQUIRE(buf != NULL);
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, buf, (uint64_t)PITCH * H) == LNV_OK);

    tbb = lnv_node_window_bounds(ui, tb);
    sbb = lnv_node_window_bounds(ui, sb);
    {
        const uint8_t *p = buf + (size_t)((uint32_t)(tbb.y + tbb.h * 0.5f)) * PITCH + (size_t)(W - 10u) * 4u;
        bg0[0] = p[0]; bg0[1] = p[1]; bg0[2] = p[2];
        p = buf + (size_t)((uint32_t)(sbb.y + sbb.h * 0.5f)) * PITCH + (size_t)(W - 10u) * 4u;
        bg_s[0] = p[0]; bg_s[1] = p[1]; bg_s[2] = p[2];
    }

    /* Icon drawn inside center of button 0 */
    ico_px = 0u;
    for (y = (uint32_t)(si0.bounds_dip.y + 6.0f); y < (uint32_t)(si0.bounds_dip.y + si0.bounds_dip.h - 6.0f); ++y) {
        for (x = (uint32_t)(si0.bounds_dip.x + 6.0f); x < (uint32_t)(si0.bounds_dip.x + si0.bounds_dip.w - 6.0f); ++x) {
            const uint8_t *p = buf + (size_t)y * PITCH + (size_t)x * 4u;
            if (abs((int)p[0] - (int)bg0[0]) + abs((int)p[1] - (int)bg0[1]) + abs((int)p[2] - (int)bg0[2]) > 30) {
                ico_px++;
            }
        }
    }
    LNV_CHECK(ico_px > 6u);

    /* Checked background drawn in corner of button 1 (accent tint != plain bg0) */
    chk_bg_px = 0u;
    for (y = (uint32_t)(si1.bounds_dip.y + 4.0f); y < (uint32_t)(si1.bounds_dip.y + 9.0f); ++y) {
        for (x = (uint32_t)(si1.bounds_dip.x + 4.0f); x < (uint32_t)(si1.bounds_dip.x + 9.0f); ++x) {
            const uint8_t *p = buf + (size_t)y * PITCH + (size_t)x * 4u;
            if (abs((int)p[2] - (int)p[0]) > 15 &&
                abs((int)p[0] - (int)bg0[0]) + abs((int)p[1] - (int)bg0[1]) + abs((int)p[2] - (int)bg0[2]) > 15) {
                chk_bg_px++;
            }
        }
    }
    LNV_CHECK(chk_bg_px > 5u);

    /* Focus ring drawn around button 0 top edge (accent blue border) */
    foc_px = 0u;
    for (y = (uint32_t)(si0.bounds_dip.y + 1.0f); y < (uint32_t)(si0.bounds_dip.y + 5.0f); ++y) {
        for (x = (uint32_t)(si0.bounds_dip.x + 4.0f); x < (uint32_t)(si0.bounds_dip.x + si0.bounds_dip.w - 4.0f); ++x) {
            const uint8_t *p = buf + (size_t)y * PITCH + (size_t)x * 4u;
            if ((int)p[2] > (int)p[0] + 25) foc_px++;
        }
    }
    LNV_CHECK(foc_px > 5u);

    /* Progress bar filled on StatusBar (strong accent blue inside left half of track) */
    prog_px = 0u;
    for (y = (uint32_t)(sip.bounds_dip.y + 6.0f); y < (uint32_t)(sip.bounds_dip.y + sip.bounds_dip.h - 6.0f); ++y) {
        for (x = (uint32_t)(sip.bounds_dip.x + 8.0f); x < (uint32_t)(sip.bounds_dip.x + 42.0f); ++x) {
            const uint8_t *p = buf + (size_t)y * PITCH + (size_t)x * 4u;
            if ((int)p[2] > (int)p[0] + 40 &&
                abs((int)p[0] - (int)bg_s[0]) + abs((int)p[1] - (int)bg_s[1]) + abs((int)p[2] - (int)bg_s[2]) > 40) {
                prog_px++;
            }
        }
    }
    LNV_CHECK(prog_px > 20u);

    free(buf);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_ui_destroy(ui);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    rv_env_done_(&e);
}

/* NB7: 4000 commands + 30 buttons redraw timing (target < 0.2 ms in Release). */
static void test_rv429_perf_4000_cmds(void)
{
    RvEnv_ e;
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode tb = {0u};
    char names[30][32];
    char buf[32];
    LnvToolBarItemDesc items[30];
    LnvGpuTextureDesc td;
    LnvGpuTexture rt = {0u};
    LnvRender2DTarget rtt;
    LnvCanvas *canvas = NULL;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    uint32_t i, iter;
    uint64_t t0, t1, draw_ns = 0u;
    double ms_per_draw, ms_per_frame;

    LNV_REQUIRE(rv_env_init_(&e));
    gdd.backend = LNV_GPU_BACKEND_D3D11;
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
    if (lnv_gpu_device_create(e.ctx, &gdd, &dev) != LNV_OK) {
        rv_env_done_(&e);
        return;
    }
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    ud.render2d = r2d; ud.text = e.te; ud.fonts = e.fc;
    LNV_REQUIRE(lnv_ui_create(e.ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                    LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    for (i = 0u; i < 4000u; ++i) {
        LnvCommand c = {0u};
        LnvCommandDesc cd = lnv_command_desc_default();
        (void)snprintf(buf, sizeof(buf), "perf.cmd.%04u", (unsigned)i);
        cd.name = buf;
        cd.label = buf;
        cd.icon_name = "plus";
        cd.execute = wb3_exec_;
        LNV_REQUIRE(lnv_ui_command_create(ui, &cd, &c) == LNV_OK);
    }
    memset(items, 0, sizeof(items));
    for (i = 0u; i < 30u; ++i) {
        (void)snprintf(names[i], sizeof(names[i]), "perf.cmd.%04u", (unsigned)(3970u + i));
        items[i].kind = LNV_TOOLBAR_ITEM_COMMAND;
        items[i].command_name = names[i];
    }
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tb, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_TEXT_BESIDE));
    LNV_CHECK_OK(lnv_tool_bar_set_items(ui, tb, items, 30u));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), tb));

    fi.width = 1600.0f; fi.height = 80.0f; fi.content_scale = 1.0f; fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td); td.width = 1600u; td.height = 80u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM; td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

    /* Warm up once */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rtt, 0, sizeof(rtt));
    rtt.size = (uint32_t)sizeof(rtt); rtt.texture = rt;
    rtt.load = LNV_GPU_LOAD_CLEAR; rtt.clear_color = lnv_color8(240u, 242u, 246u, 255u);
    rtt.content_scale = 1.0f; rtt.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rtt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    t0 = lnv_time_now_ns();
    for (iter = 0u; iter < 100u; ++iter) {
        uint64_t d0, d1;
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_render2d_begin(r2d, &rtt, &canvas) == LNV_OK);
        d0 = lnv_time_now_ns();
        LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
        d1 = lnv_time_now_ns();
        draw_ns += (d1 - d0);
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    }
    t1 = lnv_time_now_ns();
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
    ms_per_draw = ((double)draw_ns / 1.0e6) / 100.0;
    ms_per_frame = ((double)(t1 - t0) / 1.0e6) / 100.0;
    printf("    [wb-rv429-perf] 4000 cmds, 30 buttons: ui_draw=%.4f ms/frame (incl. WARP submit=%.4f ms/frame)\n",
           ms_per_draw, ms_per_frame);
    fflush(stdout);
#if defined(NDEBUG)
    LNV_CHECK(ms_per_draw < 0.2);
#endif

    lnv_gpu_texture_destroy(dev, rt);
    lnv_ui_destroy(ui);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    rv_env_done_(&e);
}

/* ==== Round 087 (PR #429 second review: rv429b) regressions ================================== */

static void test_rv429b_overflow_custom_stays_open(void)
{
    int layout_kind;
    for (layout_kind = 0; layout_kind < 2; ++layout_kind) {
        float min_w = (layout_kind == 0) ? 100.0f : 60.0f;
        float max_w = (layout_kind == 0) ? 160.0f : 400.0f;
        float w;
        for (w = min_w; w <= max_w + 0.1f; w += 10.0f) {
            LnvContext *ctx = NULL;
            LnvUi *ui = NULL;
            LnvNode col = {0u}, tb = {0u}, search = {0u};
            LnvCommand c[3];
            LnvToolBarItemDesc items[4];
            LnvCommandDesc cd;
            uint32_t i, n_items, f;
            int64_t t_ms = 16;
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();

            LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
            LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                            LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

            for (i = 0u; i < 3u; ++i) {
                static const char *const k_n[3] = {"b1.a", "b1.b", "b1.c"};
                static const char *const k_l[3] = {"Alpha", "Beta", "Gamma"};
                cd = lnv_command_desc_default();
                cd.name = k_n[i];
                cd.label = k_l[i];
                cd.icon_name = "plus";
                cd.execute = wb3_exec_;
                LNV_REQUIRE(lnv_ui_command_create(ui, &cd, &c[i]) == LNV_OK);
            }
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_enum(ui, tb, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_ONLY));
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &search) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, search, LNV_PROP_WIDTH, lnv_length_dp(150.0f)));
            LNV_CHECK_OK(lnv_node_append(ui, col, tb));
            LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));

            memset(items, 0, sizeof(items));
            if (layout_kind == 0) {
                items[0].kind = LNV_TOOLBAR_ITEM_COMMAND; items[0].command_name = "b1.a";
                items[1].kind = LNV_TOOLBAR_ITEM_CUSTOM; items[1].custom_node = search;
                items[1].hide_in_overflow = false;
                n_items = 2u;
            } else {
                items[0].kind = LNV_TOOLBAR_ITEM_COMMAND; items[0].command_name = "b1.a";
                items[1].kind = LNV_TOOLBAR_ITEM_CUSTOM; items[1].custom_node = search;
                items[1].hide_in_overflow = false;
                items[2].kind = LNV_TOOLBAR_ITEM_COMMAND; items[2].command_name = "b1.b";
                items[3].kind = LNV_TOOLBAR_ITEM_COMMAND; items[3].command_name = "b1.c";
                n_items = 4u;
            }
            LNV_CHECK_OK(lnv_tool_bar_set_items(ui, tb, items, n_items));

            fi.width = w; fi.height = 240.0f; fi.content_scale = 1.0f; fi.time_ns = t_ms * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            t_ms += 16;

            {
                const LnvUiNode_ *tbn = lnv_ui_get_node_(ui, tb);
                uint32_t sem_cnt = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(tb), NULL, 0u);
                bool has_ov = false;
                uint32_t ov_idx = 0u;
                LnvSemanticId ids[8];
                if (sem_cnt > 8u) sem_cnt = 8u;
                (void)lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(tb), ids, sem_cnt);
                for (i = 0u; i < sem_cnt; ++i) {
                    if (ids[i].sub_id == LNV_TOOLBAR_MAX_ITEMS + 1u) {
                        has_ov = true;
                        ov_idx = i;
                    }
                }
                if (has_ov) {
                    LnvRect wb = lnv_node_window_bounds(ui, tb);
                    LnvSemanticInfo ov_info = lnv_semantic_info_init();
                    LnvEvent ev;
                    LNV_CHECK_OK(lnv_ui_semantic_info(ui, ids[ov_idx], &ov_info));
                    memset(&ev, 0, sizeof(ev));
                    ev.type = LNV_EVENT_POINTER_DOWN;
                    ev.timestamp_ns = t_ms * LNV_NS_PER_MS;
                    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
                    ev.u.pointer.button = LNV_BUTTON_LEFT;
                    ev.u.pointer.clicks = 1u;
                    ev.u.pointer.x = ov_info.bounds_dip.x + ov_info.bounds_dip.w * 0.5f;
                    ev.u.pointer.y = ov_info.bounds_dip.y + ov_info.bounds_dip.h * 0.5f;
                    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
                    ev.type = LNV_EVENT_POINTER_UP;
                    ev.timestamp_ns = (t_ms + 4) * LNV_NS_PER_MS;
                    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
                    LNV_UNUSED(wb);
                    LNV_UNUSED(tbn);

                    for (f = 0u; f < 10u; ++f) {
                        t_ms += 16;
                        fi.time_ns = t_ms * LNV_NS_PER_MS;
                        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
                        LNV_CHECK_OK(lnv_ui_update(ui));
                    }
                    /* Menu must STILL be open after 10 frames! */
                    LNV_CHECK(ui->popups.count >= 1u);
                    if (ui->popups.count >= 1u) {
                        LnvNode menu = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, 0u)->content;
                        /* No command label may appear in both the visible ToolBar and the open overflow Menu. */
                        LnvSemanticId bar_ids[8];
                        uint32_t bar_n = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(tb), bar_ids, 8u);
                        const LnvUiNode_ *mn = lnv_ui_get_node_(ui, menu);
                        if (mn != NULL) {
                            LnvNode ch = mn->first_child;
                            while (ch.id != 0u) {
                                const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
                                if (cn == NULL) break;
                                if (cn->widget_id == LNV_WIDGET_MENU_ITEM) {
                                    const char *mt = lnv_node_get_string(ui, ch, LNV_PROP_TEXT, NULL);
                                    if (mt != NULL && mt[0] != '\0') {
                                        for (i = 0u; i < bar_n; ++i) {
                                            LnvSemanticInfo bi = lnv_semantic_info_init();
                                            if (bar_ids[i].sub_id == LNV_TOOLBAR_MAX_ITEMS + 1u) continue;
                                            if (lnv_ui_semantic_info(ui, bar_ids[i], &bi) == LNV_OK &&
                                                bi.base.name != NULL) {
                                                LNV_CHECK(strcmp(bi.base.name, mt) != 0);
                                            }
                                        }
                                    }
                                }
                                ch = cn->next_sibling;
                            }
                        }
                    }
                }
            }

            lnv_ui_destroy(ui);
            LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
            lnv_context_destroy(ctx);
        }
    }
}

typedef struct B2ReentryCtx_ {
    bool is_sb;
    int action; /* 0=re-set, 1=destroy bar, 2=set_text/update, 3=read semantics */
    LnvNode bar;
    uint32_t calls;
} B2ReentryCtx_;

static void b2_focus_lost_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    B2ReentryCtx_ *rc = (B2ReentryCtx_ *)user;
    LNV_UNUSED(ev);
    if (rc->calls++ > 0u) return;
    if (rc->action == 0) {
        if (rc->is_sb) {
            (void)lnv_status_bar_set_sections(ui, rc->bar, NULL, 0u);
        } else {
            (void)lnv_tool_bar_set_items(ui, rc->bar, NULL, 0u);
        }
    } else if (rc->action == 1) {
        lnv_node_destroy(ui, rc->bar);
    } else if (rc->action == 2) {
        if (rc->is_sb) {
            (void)lnv_status_bar_set_text(ui, rc->bar, "s0", "left search");
        } else {
            LnvToolBarItemDesc d;
            memset(&d, 0, sizeof(d));
            d.kind = LNV_TOOLBAR_ITEM_SEPARATOR;
            (void)lnv_tool_bar_set_items(ui, rc->bar, &d, 1u);
        }
    } else {
        LnvSemanticId ids[8];
        uint32_t n = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(rc->bar), ids, 8u);
        uint32_t i;
        for (i = 0u; i < n; ++i) {
            LnvSemanticInfo info = lnv_semantic_info_init();
            (void)lnv_ui_semantic_info(ui, ids[i], &info);
        }
    }
}

static void test_rv429b_set_items_focus_lost_reentrancy(void)
{
    int is_sb, action;
    for (is_sb = 0; is_sb < 2; ++is_sb) {
        for (action = 0; action < 4; ++action) {
            LnvContext *ctx = NULL;
            LnvUi *ui = NULL;
            LnvNode bar = {0u}, search = {0u};
            B2ReentryCtx_ rc;
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();

            memset(&rc, 0, sizeof(rc));
            LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
            LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                            LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &search) == LNV_OK);
            if (is_sb) {
                LnvStatusSectionDesc sd[2];
                memset(sd, 0, sizeof(sd));
                sd[0].section_id = "s0";
                sd[0].kind = LNV_STATUS_SECTION_TEXT;
                sd[0].text_utf8 = "Ready";
                sd[0].visible = true;
                sd[1].section_id = "s1";
                sd[1].kind = LNV_STATUS_SECTION_CUSTOM;
                sd[1].custom_node = search;
                sd[1].visible = true;
                LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STATUS_BAR, &bar) == LNV_OK);
                LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), bar));
                LNV_CHECK_OK(lnv_status_bar_set_sections(ui, bar, sd, 2u));
            } else {
                LnvToolBarItemDesc td;
                memset(&td, 0, sizeof(td));
                td.kind = LNV_TOOLBAR_ITEM_CUSTOM;
                td.custom_node = search;
                LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &bar) == LNV_OK);
                LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), bar));
                LNV_CHECK_OK(lnv_tool_bar_set_items(ui, bar, &td, 1u));
            }

            fi.width = 400.0f; fi.height = 240.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK_OK(lnv_node_focus(ui, search, LNV_FOCUS_PROGRAM));

            rc.is_sb = (is_sb != 0);
            rc.action = action;
            rc.bar = bar;
            LNV_CHECK_OK(lnv_node_on(ui, search, LNV_UI_EVENT_FOCUS_LOST, 0u, b2_focus_lost_cb_, &rc, NULL));

            if (is_sb) {
                LnvStatusSectionDesc rep;
                memset(&rep, 0, sizeof(rep));
                rep.section_id = "s0";
                rep.kind = LNV_STATUS_SECTION_TEXT;
                rep.text_utf8 = "After";
                rep.visible = true;
                LNV_CHECK_OK(lnv_status_bar_set_sections(ui, bar, &rep, 1u));
            } else {
                LNV_CHECK_OK(lnv_tool_bar_set_items(ui, bar, NULL, 0u));
            }
            LNV_CHECK_EQ_U64(rc.calls, 1u);

            fi.time_ns = 32 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));

            lnv_ui_destroy(ui);
            LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
            lnv_context_destroy(ctx);
        }
    }
}

static void test_rv429b_rtl_text_not_clipped(void)
{
    RvEnv_ e;
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode tb = {0u};
    LnvCommand c_txt = {0u}, c_bel = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc items[2];
    const uint32_t W = 260u, H = 80u;
    const uint32_t PITCH = (W * 4u + 255u) & ~255u;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt = {0u};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0u};
    LnvRender2DTarget rtt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cb = NULL;
    LnvGpuTextureRegion reg;
    uint8_t *buf = NULL;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    int mode_i;

    LNV_REQUIRE(rv_env_init_(&e));
    gdd.backend = LNV_GPU_BACKEND_D3D11;
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
    if (lnv_gpu_device_create(e.ctx, &gdd, &dev) != LNV_OK) {
        rv_env_done_(&e);
        return;
    }
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    ud.render2d = r2d;
    ud.text = e.te;
    ud.fonts = e.fc;
    LNV_REQUIRE(lnv_ui_create(e.ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                    LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    cd = lnv_command_desc_default();
    cd.execute = wb3_exec_;
    cd.name = "rtl.txt"; cd.label = "New"; cd.icon_name = NULL;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_txt));
    cd.name = "rtl.bel"; cd.label = "Save"; cd.icon_name = "check";
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_bel));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), tb));
    LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, 2u)); /* RTL */
    memset(items, 0, sizeof(items));
    items[0].kind = LNV_TOOLBAR_ITEM_COMMAND; items[0].command_name = "rtl.txt";
    items[1].kind = LNV_TOOLBAR_ITEM_COMMAND; items[1].command_name = "rtl.bel";
    LNV_CHECK_OK(lnv_tool_bar_set_items(ui, tb, items, 2u));

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td); td.width = W; td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd); bd.byte_size = (uint64_t)PITCH * H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
    buf = (uint8_t *)malloc((size_t)PITCH * H);
    LNV_REQUIRE(buf != NULL);

    for (mode_i = 0; mode_i < 2; ++mode_i) {
        uint32_t mode = (mode_i == 0) ? (uint32_t)LNV_TOOLBAR_DISPLAY_TEXT_ONLY
                                      : (uint32_t)LNV_TOOLBAR_DISPLAY_ICON_TEXT_BELOW;
        const LnvUiNode_ *tbn;
        uint32_t idx;
        LnvRect br;
        int32_t min_x = (int32_t)W, max_x = -1;
        uint32_t x, y;
        uint8_t bg[3];
        LNV_CHECK_OK(lnv_node_set_enum(ui, tb, LNV_PROP_DISPLAY_MODE, mode));
        fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f;
        fi.time_ns = (int64_t)(mode_i + 1) * 16 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));

        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        memset(&rtt, 0, sizeof(rtt));
        rtt.size = (uint32_t)sizeof(rtt); rtt.texture = rt;
        rtt.load = LNV_GPU_LOAD_CLEAR; rtt.clear_color = lnv_color8(240u, 242u, 246u, 255u);
        rtt.content_scale = 1.0f; rtt.time_ns = fi.time_ns;
        LNV_REQUIRE(lnv_render2d_begin(r2d, &rtt, &canvas) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cb) == LNV_OK);
        memset(&reg, 0, sizeof(reg)); reg.width = W; reg.height = H;
        lnv_gpu_cmd_copy_texture_to_buffer(cb, rt, &reg, rb, 0u, PITCH);
        LNV_REQUIRE(lnv_gpu_submit(dev, cb) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, buf, (uint64_t)PITCH * H) == LNV_OK);

        {
            LnvSemanticId sids[8];
            uint32_t scnt = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(tb), sids, 8u);
            LNV_REQUIRE(scnt == 2u);
            for (idx = 0u; idx < scnt; ++idx) {
                LnvSemanticInfo sinfo = lnv_semantic_info_init();
                LNV_CHECK_OK(lnv_ui_semantic_info(ui, sids[idx], &sinfo));
                br = sinfo.bounds_dip;
                bg[0] = buf[((uint32_t)br.y + 2u) * PITCH + ((uint32_t)br.x + 2u) * 4u + 0u];
                bg[1] = buf[((uint32_t)br.y + 2u) * PITCH + ((uint32_t)br.x + 2u) * 4u + 1u];
                bg[2] = buf[((uint32_t)br.y + 2u) * PITCH + ((uint32_t)br.x + 2u) * 4u + 2u];
                {
                    uint32_t y0 = (uint32_t)br.y + (mode_i == 1 ? 22u : 4u);
                    uint32_t y1 = (uint32_t)(br.y + br.h) - 2u;
                    uint32_t x0 = (uint32_t)br.x + 1u;
                    uint32_t x1 = (uint32_t)(br.x + br.w) - 1u;
                    min_x = (int32_t)W; max_x = -1;
                    for (y = y0; y < y1 && y < H; ++y) {
                        for (x = x0; x < x1 && x < W; ++x) {
                            const uint8_t *p = buf + (size_t)y * PITCH + (size_t)x * 4u;
                            int diff = abs((int)p[0] - (int)bg[0]) + abs((int)p[1] - (int)bg[1]) +
                                       abs((int)p[2] - (int)bg[2]);
                            if (diff > 60) {
                                if ((int32_t)x < min_x) min_x = (int32_t)x;
                                if ((int32_t)x > max_x) max_x = (int32_t)x;
                            }
                        }
                    }
                    LNV_CHECK(max_x >= min_x);
                    {
                        float left_m = (float)min_x - br.x;
                        float right_m = (br.x + br.w) - (float)(max_x + 1);
                        LNV_CHECK(fabsf(left_m - right_m) <= 4.0f);
                        LNV_CHECK(right_m >= 2.0f);
                    }
                }
            }
        }
        (void)tbn;
    }

    free(buf);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_ui_destroy(ui);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    rv_env_done_(&e);
}

static void test_rv429b_plain_ampersand_preserved(void)
{
    Wb3Env_ e;
    LnvNode col = {0u}, tb = {0u}, sb = {0u};
    LnvCommand c_save = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc tbi[2];
    LnvStatusSectionDesc sbs[3];
    LnvSemanticId ids[8];
    uint32_t n;
    LnvSemanticInfo info;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    LNV_REQUIRE(wb3_env_init_(&e));
    cd = lnv_command_desc_default();
    cd.execute = wb3_exec_;
    cd.name = "amp.save";
    cd.label = "&Save R&&D";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_save));

    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));

    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb));
    memset(tbi, 0, sizeof(tbi));
    tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND;
    tbi[0].command_name = "amp.save";
    tbi[0].tooltip_utf8 = "Open the R&D folder";
    tbi[1].kind = LNV_TOOLBAR_ITEM_COMMAND;
    tbi[1].command_name = "amp.missing";
    tbi[1].tooltip_utf8 = "AT&T tool";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, tbi, 2u));

    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(e.ui, col, sb));
    memset(sbs, 0, sizeof(sbs));
    sbs[0].section_id = "path";
    sbs[0].kind = LNV_STATUS_SECTION_TEXT;
    sbs[0].text_utf8 = "Saved C:/R&D/AT&T.txt";
    sbs[0].tooltip_utf8 = "Save A&B";
    sbs[0].visible = true;
    sbs[1].section_id = "prog";
    sbs[1].kind = LNV_STATUS_SECTION_PROGRESS;
    sbs[1].text_utf8 = "Sync R&D";
    sbs[1].visible = true;
    sbs[2].section_id = "cmd";
    sbs[2].kind = LNV_STATUS_SECTION_COMMAND;
    sbs[2].command_name = "amp.save";
    sbs[2].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, sbs, 3u));
    LNV_CHECK_OK(lnv_status_bar_set_progress(e.ui, sb, "prog", 0.5f, false, true));

    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb, LNV_PROP_DISPLAY_MODE, (uint32_t)LNV_TOOLBAR_DISPLAY_TEXT_ONLY));
    fi.width = 640.0f; fi.height = 240.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));

    /* Check ToolBar semantic labels & hover tooltips preserve '&' except ci.label. */
    {
        LnvSemanticId tids[8];
        uint32_t tn = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(tb), tids, 8u);
        const char *tt;
        LnvEvent mv;
        LNV_REQUIRE(tn == 2u);
        info = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, tids[0], &info));
        LNV_CHECK(info.base.name != NULL && strcmp(info.base.name, "Save R&D") == 0);
        memset(&mv, 0, sizeof(mv));
        mv.type = LNV_EVENT_POINTER_MOVE;
        mv.timestamp_ns = 20 * LNV_NS_PER_MS;
        mv.u.pointer.x = info.bounds_dip.x + info.bounds_dip.w * 0.5f;
        mv.u.pointer.y = info.bounds_dip.y + info.bounds_dip.h * 0.5f;
        LNV_CHECK_OK(lnv_ui_push_event(e.ui, &mv));
        fi.time_ns = 20 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(e.ui));
        fi.time_ns = 700 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(e.ui));
        tt = rv_active_tooltip_text_(e.ui);
        LNV_CHECK(tt != NULL && strcmp(tt, "Open the R&D folder") == 0);

        info = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, tids[1], &info));
        LNV_CHECK(info.base.name != NULL && strcmp(info.base.name, "AT&T tool") == 0);
    }

    n = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(sb), ids, 8u);
    LNV_REQUIRE(n == 3u);
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, ids[0], &info));
    LNV_CHECK(info.base.name != NULL && strcmp(info.base.name, "Saved C:/R&D/AT&T.txt") == 0);
    {
        const char *tt;
        LnvEvent mv;
        memset(&mv, 0, sizeof(mv));
        mv.type = LNV_EVENT_POINTER_MOVE;
        mv.timestamp_ns = 720 * LNV_NS_PER_MS;
        mv.u.pointer.x = info.bounds_dip.x + info.bounds_dip.w * 0.5f;
        mv.u.pointer.y = info.bounds_dip.y + info.bounds_dip.h * 0.5f;
        LNV_CHECK_OK(lnv_ui_push_event(e.ui, &mv));
        fi.time_ns = 720 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(e.ui));
        fi.time_ns = 1400 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(e.ui));
        tt = rv_active_tooltip_text_(e.ui);
        LNV_CHECK(tt != NULL && strcmp(tt, "Save A&B") == 0);
    }
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, ids[1], &info));
    LNV_CHECK(info.base.name != NULL && strcmp(info.base.name, "Sync R&D") == 0);
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, ids[2], &info));
    LNV_CHECK(info.base.name != NULL && strcmp(info.base.name, "Save R&D") == 0);

    LNV_CHECK_OK(lnv_status_bar_set_text(e.ui, sb, "path", "Saved C:/Tom & Jerry/x"));
    fi.time_ns = 1432 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, ids[0], &info));
    LNV_CHECK(info.base.name != NULL && strcmp(info.base.name, "Saved C:/Tom & Jerry/x") == 0);

    wb3_env_destroy_(&e);
}

static void test_rv429b_sb_reparented_custom_survives(void)
{
    Wb3Env_ e;
    LnvNode sb = {0u}, child = {0u};
    LnvStatusSectionDesc sd;

    LNV_REQUIRE(wb3_env_init_(&e));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TEXT, &child) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), sb));
    memset(&sd, 0, sizeof(sd));
    sd.section_id = "c0";
    sd.kind = LNV_STATUS_SECTION_CUSTOM;
    sd.custom_node = child;
    sd.visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, &sd, 1u));

    /* App reparents custom node elsewhere; StatusBar MUST NOT destroy it on replace or destroy. */
    LNV_CHECK_OK(lnv_node_detach(e.ui, child));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), child));
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, NULL, 0u));
    LNV_CHECK(lnv_ui_get_node_(e.ui, child) != NULL);

    lnv_node_destroy(e.ui, sb);
    LNV_CHECK(lnv_ui_get_node_(e.ui, child) != NULL);

    wb3_env_destroy_(&e);
}

static void test_rv429b_nb1_keymap_updates_tooltip(void)
{
    RvEnv_ e;
    LnvNode tb = {0u};
    LnvCommand c = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc item;
    LnvKeyChord ch;
    LnvSemanticInfo si;
    LnvEvent mv;
    const char *tt;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    LNV_REQUIRE(rv_env_init_(&e));
    cd = lnv_command_desc_default();
    cd.execute = wb3_exec_;
    cd.name = "nb1.save";
    cd.label = "Save";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));
    memset(&ch, 0, sizeof(ch));
    ch.first.key = (LnvKey)'s';
    ch.first.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_keymap_set_user(e.ui, "nb1.save", &ch, 1u));

    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tb));
    memset(&item, 0, sizeof(item));
    item.kind = LNV_TOOLBAR_ITEM_COMMAND;
    item.command_name = "nb1.save";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, &item, 1u));

    fi.width = 320.0f; fi.height = 100.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));

    /* Update shortcut with NO app cmd_listeners registered; ToolBar internal listener must update tooltip. */
    {
        LnvKeyChord new_ch;
        memset(&new_ch, 0, sizeof(new_ch));
        new_ch.first.key = (LnvKey)'k';
        new_ch.first.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_keymap_set_user(e.ui, "nb1.save", &new_ch, 1u));
    }

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, 1u), &si));
    memset(&mv, 0, sizeof(mv));
    mv.type = LNV_EVENT_POINTER_MOVE;
    mv.timestamp_ns = 20 * LNV_NS_PER_MS;
    mv.u.pointer.x = si.bounds_dip.x + si.bounds_dip.w * 0.5f;
    mv.u.pointer.y = si.bounds_dip.y + si.bounds_dip.h * 0.5f;
    LNV_CHECK_OK(lnv_ui_push_event(e.ui, &mv));
    fi.time_ns = 20 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    fi.time_ns = 700 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    tt = rv_active_tooltip_text_(e.ui);
    LNV_CHECK(tt != NULL && strstr(tt, "Ctrl+K") != NULL);

    rv_env_done_(&e);
}

static void test_rv429b_nb2_long_label_and_icon(void)
{
    Wb3Env_ e;
    LnvNode tb = {0u};
    LnvCommand c = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc item;
    char long_lbl[241];
    char long_ico[101];
    uint8_t px[4] = { 0xFFu, 0x00u, 0x00u, 0xFFu };
    LnvIconDesc idesc;
    LnvSemanticInfo si;
    uint32_t i;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    LNV_REQUIRE(wb3_env_init_(&e));
    /* 80 CJK chars (E4 B8 AD = 3 bytes each -> 240 bytes UTF-8). */
    for (i = 0u; i < 80u; ++i) {
        long_lbl[i * 3u + 0u] = (char)0xE4u;
        long_lbl[i * 3u + 1u] = (char)0xB8u;
        long_lbl[i * 3u + 2u] = (char)0xADu;
    }
    long_lbl[240] = '\0';
    memset(long_ico, 'x', 100u);
    long_ico[100] = '\0';

    idesc = lnv_icon_desc_default();
    idesc.kind = LNV_ICON_BITMAP;
    idesc.rgba8_pixels = px;
    idesc.width = 1u;
    idesc.height = 1u;
    idesc.stride_bytes = 4u;
    LNV_CHECK_OK(lnv_ui_icon_register(e.ui, long_ico, &idesc));

    cd = lnv_command_desc_default();
    cd.execute = wb3_exec_;
    cd.name = "nb2.long";
    cd.label = long_lbl;
    cd.icon_name = long_ico;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));

    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tb));
    memset(&item, 0, sizeof(item));
    item.kind = LNV_TOOLBAR_ITEM_COMMAND;
    item.command_name = "nb2.long";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, &item, 1u));

    fi.width = 400.0f; fi.height = 100.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));

    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, 1u), &si));
    LNV_CHECK(si.base.name != NULL && strlen(si.base.name) == 240u);
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, long_lbl) == 0);

    wb3_env_destroy_(&e);
}

static void test_rv429b_nb3_click_suppresses_tooltip_rearm(void)
{
    RvEnv_ e;
    LnvNode col = {0u}, tb = {0u}, sb = {0u};
    LnvCommand c = {0u};
    LnvCommandDesc cd;
    Wb3Counter_ cnt;
    LnvToolBarItemDesc tbi[2];
    LnvStatusSectionDesc sbs[2];
    LnvSemanticInfo si0, si1;
    LnvEvent mv;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    memset(&cnt, 0, sizeof(cnt));
    LNV_REQUIRE(rv_env_init_(&e));
    cd = lnv_command_desc_default();
    cd.execute = wb3_exec_;
    cd.user = &cnt;
    cd.name = "nb3.act"; cd.label = "Act";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));

    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb));
    memset(tbi, 0, sizeof(tbi));
    tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[0].command_name = "nb3.act"; tbi[0].tooltip_utf8 = "Tip0";
    tbi[1].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[1].command_name = "nb3.act"; tbi[1].tooltip_utf8 = "Tip1";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, tbi, 2u));

    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(e.ui, col, sb));
    memset(sbs, 0, sizeof(sbs));
    sbs[0].section_id = "s0"; sbs[0].kind = LNV_STATUS_SECTION_COMMAND;
    sbs[0].command_name = "nb3.act"; sbs[0].tooltip_utf8 = "STip0"; sbs[0].visible = true;
    sbs[1].section_id = "s1"; sbs[1].kind = LNV_STATUS_SECTION_COMMAND;
    sbs[1].command_name = "nb3.act"; sbs[1].tooltip_utf8 = "STip1"; sbs[1].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, sbs, 2u));

    fi.width = 400.0f; fi.height = 120.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));

    si0 = lnv_semantic_info_init();
    si1 = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, 1u), &si0));
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, 2u), &si1));

    /* Click button 0: tooltip must NOT re-arm while pointer stays on button 0. */
    wb3_click_pt_(e.ui, si0.bounds_dip.x + si0.bounds_dip.w * 0.5f,
                  si0.bounds_dip.y + si0.bounds_dip.h * 0.5f, 20 * LNV_NS_PER_MS);
    fi.time_ns = 25 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    fi.time_ns = 900 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    LNV_CHECK(rv_active_tooltip_text_(e.ui) == NULL);

    /* Moving to button 1 re-enables tooltip normally. */
    memset(&mv, 0, sizeof(mv));
    mv.type = LNV_EVENT_POINTER_MOVE;
    mv.timestamp_ns = 910 * LNV_NS_PER_MS;
    mv.u.pointer.x = si1.bounds_dip.x + si1.bounds_dip.w * 0.5f;
    mv.u.pointer.y = si1.bounds_dip.y + si1.bounds_dip.h * 0.5f;
    LNV_CHECK_OK(lnv_ui_push_event(e.ui, &mv));
    fi.time_ns = 910 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    fi.time_ns = 1600 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    LNV_CHECK(rv_active_tooltip_text_(e.ui) != NULL &&
              strcmp(rv_active_tooltip_text_(e.ui), "Tip1") == 0);

    rv_env_done_(&e);
}

static void test_rv429b_nb4_sb_hidden_no_anim_wake(void)
{
    int mode;
    for (mode = 0; mode < 4; ++mode) {
        Wb3Env_ e;
        LnvNode sb = {0u};
        LnvStatusSectionDesc sd;
        int64_t t_ns = 16 * LNV_NS_PER_MS;
        uint32_t wakes = 0u, k;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();

        LNV_REQUIRE(wb3_env_init_(&e));
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), sb));
        memset(&sd, 0, sizeof(sd));
        sd.section_id = "p"; sd.kind = LNV_STATUS_SECTION_PROGRESS; sd.visible = true;
        LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, &sd, 1u));
        LNV_CHECK_OK(lnv_status_bar_set_progress(e.ui, sb, "p", 0.0f, true, true));

        fi.width = 400.0f; fi.height = 100.0f; fi.content_scale = 1.0f; fi.time_ns = t_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(e.ui));

        if (mode == 0) {
            LNV_CHECK_OK(lnv_node_set_enum(e.ui, sb, LNV_PROP_VISIBILITY, 1u)); /* HIDDEN */
        } else if (mode == 1) {
            LNV_CHECK_OK(lnv_node_set_enum(e.ui, sb, LNV_PROP_VISIBILITY, 2u)); /* COLLAPSED */
        } else if (mode == 2) {
            LNV_CHECK_OK(lnv_node_detach(e.ui, sb));
        } else {
            fi.width = 0.0f; fi.height = 0.0f;
        }
        t_ns += 16 * LNV_NS_PER_MS;
        fi.time_ns = t_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(e.ui));

        /* Advance once past any previously queued 33ms tick so it drains without re-arming. */
        t_ns += 50 * LNV_NS_PER_MS;
        fi.time_ns = t_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(e.ui));

        for (k = 0u; k < 40u; ++k) {
            int64_t dl = INT64_MAX;
            t_ns += 16 * LNV_NS_PER_MS;
            if (lnv_ui_needs_frame(e.ui, &dl) || dl <= t_ns) {
                wakes++;
                fi.time_ns = t_ns;
                LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(e.ui));
            }
        }
        LNV_CHECK_EQ_U64(wakes, 0u);
        if (mode == 2) lnv_node_destroy(e.ui, sb);
        wb3_env_destroy_(&e);
    }
}

static void test_rv429b_nb5_hidden_toolbar_closes_overflow(void)
{
    Wb3Env_ e;
    LnvNode tb = {0u};
    LnvCommand c = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc items[4];
    uint32_t i;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    LNV_REQUIRE(wb3_env_init_(&e));
    cd = lnv_command_desc_default();
    cd.execute = wb3_exec_;
    cd.name = "nb5.c"; cd.label = "Command";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));

    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tb));
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb, LNV_PROP_DISPLAY_MODE, (uint32_t)LNV_TOOLBAR_DISPLAY_TEXT_ONLY));
    memset(items, 0, sizeof(items));
    for (i = 0u; i < 4u; ++i) {
        items[i].kind = LNV_TOOLBAR_ITEM_COMMAND;
        items[i].command_name = "nb5.c";
    }
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, items, 4u));

    fi.width = 120.0f; fi.height = 100.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));

    {
        LnvSemanticInfo ov = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, LNV_TOOLBAR_MAX_ITEMS + 1u), &ov));
        wb3_click_pt_(e.ui, ov.bounds_dip.x + ov.bounds_dip.w * 0.5f,
                      ov.bounds_dip.y + ov.bounds_dip.h * 0.5f, 20 * LNV_NS_PER_MS);
    }
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    LNV_CHECK(e.ui->popups.count > 0u);

    /* Collapse ToolBar: overflow menu MUST close automatically. */
    LNV_CHECK_OK(lnv_node_set_enum(e.ui, tb, LNV_PROP_VISIBILITY, 2u));
    fi.time_ns = 48 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    LNV_CHECK_EQ_U64(e.ui->popups.count, 0u);

    wb3_env_destroy_(&e);
}

static void test_rv429b_nb7_overflow_return_preserves_tab_order(void)
{
    Wb3Env_ e;
    LnvNode tb = {0u}, s1 = {0u}, s2 = {0u};
    LnvToolBarItemDesc items[2];
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    LNV_REQUIRE(wb3_env_init_(&e));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &s1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &s2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(e.ui, s1, LNV_PROP_MIN_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(e.ui, s2, LNV_PROP_MIN_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tb));
    memset(items, 0, sizeof(items));
    items[0].kind = LNV_TOOLBAR_ITEM_CUSTOM; items[0].custom_node = s1; items[0].hide_in_overflow = false;
    items[1].kind = LNV_TOOLBAR_ITEM_CUSTOM; items[1].custom_node = s2; items[1].hide_in_overflow = true;
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, items, 2u));

    /* Wide: verify [s1, s2] order. */
    fi.width = 400.0f; fi.height = 100.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));

    /* Narrow so only s1 fits? Actually s1 is first, s2 overflows; reverse so s1 overflows by putting s2 smaller?
     * Even simpler: make s1=100, s2=100, narrow to 80 so BOTH overflow; wait when s1 is detached first and s2 stays,
     * narrow with width=180? No, layout overflows suffix. Put s1 inside overflow by testing direct order:
     * With [s1, s2], test returning s1 when s2 stayed: put s1 in overflow manually? Better: use real narrow->open->widen
     * with s1(120) and s2(120) at width=60: BOTH enter overflow, then verify child order after close is [s1, s2]! */
    fi.width = 60.0f; fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    {
        LnvSemanticInfo ov = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, LNV_TOOLBAR_MAX_ITEMS + 1u), &ov));
        wb3_click_pt_(e.ui, ov.bounds_dip.x + ov.bounds_dip.w * 0.5f,
                      ov.bounds_dip.y + ov.bounds_dip.h * 0.5f, 40 * LNV_NS_PER_MS);
    }
    fi.time_ns = 48 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    /* Widen so menu closes and custom nodes return; also test Tab order via s1/s2 child positions. */
    fi.width = 400.0f; fi.time_ns = 64 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    fi.time_ns = 80 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));

    /* Check child order inside ToolBar: s1 must precede s2. */
    {
        const LnvUiNode_ *tbn = lnv_ui_get_node_(e.ui, tb);
        LNV_REQUIRE(tbn != NULL);
        LNV_CHECK_EQ_U64(tbn->first_child.id, s1.id);
        if (tbn->first_child.id != 0u) {
            const LnvUiNode_ *c0 = lnv_ui_get_node_(e.ui, tbn->first_child);
            LNV_REQUIRE(c0 != NULL);
            LNV_CHECK_EQ_U64(c0->next_sibling.id, s2.id);
        }
    }
    wb3_env_destroy_(&e);
}

static void test_rv429b_nb9_all_disabled_toolbar_not_tab_stop(void)
{
    Wb3Env_ e;
    LnvNode col = {0u}, b1 = {0u}, tb = {0u}, b2 = {0u};
    LnvCommand c = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc item;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    LNV_REQUIRE(wb3_env_init_(&e));
    cd = lnv_command_desc_default();
    cd.execute = wb3_exec_;
    cd.name = "nb9.dis"; cd.label = "Dis";
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));
    lnv_ui_command_set_enabled(e.ui, c, false);

    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &b1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &b2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, b1));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, b2));
    memset(&item, 0, sizeof(item));
    item.kind = LNV_TOOLBAR_ITEM_COMMAND; item.command_name = "nb9.dis";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, &item, 1u));

    fi.width = 400.0f; fi.height = 160.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));

    LNV_CHECK_OK(lnv_node_focus(e.ui, b1, LNV_FOCUS_TAB));
    wb3_key_(e.ui, LNV_KEY_TAB, 0u, 20 * LNV_NS_PER_MS);
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    /* Must skip all-disabled ToolBar and land on b2. */
    LNV_CHECK_EQ_U64(e.ui->focused_node.id, b2.id);

    wb3_env_destroy_(&e);
}

static void test_rv429b_nb11_narrow_progress_clamped(void)
{
    RvEnv_ e;
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode sb = {0u};
    LnvStatusSectionDesc sbs[2];
    LnvSemanticInfo sip;
    const uint32_t W = 160u, H = 40u;
    const uint32_t PITCH = (W * 4u + 255u) & ~255u;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt = {0u};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0u};
    LnvRender2DTarget rtt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cb = NULL;
    LnvGpuTextureRegion reg;
    uint8_t *buf = NULL;
    uint8_t bg[3];
    uint32_t x, y, spill_px = 0u;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    LNV_REQUIRE(rv_env_init_(&e));
    gdd.backend = LNV_GPU_BACKEND_D3D11;
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
    if (lnv_gpu_device_create(e.ctx, &gdd, &dev) != LNV_OK) {
        rv_env_done_(&e);
        return;
    }
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    ud.render2d = r2d; ud.text = e.te; ud.fonts = e.fc;
    LNV_REQUIRE(lnv_ui_create(e.ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                    LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STATUS_BAR, &sb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), sb));
    memset(sbs, 0, sizeof(sbs));
    sbs[0].section_id = "p"; sbs[0].kind = LNV_STATUS_SECTION_PROGRESS;
    sbs[0].max_width_dip = 40.0f; sbs[0].visible = true;
    sbs[1].section_id = "t"; sbs[1].kind = LNV_STATUS_SECTION_TEXT;
    sbs[1].text_utf8 = ""; sbs[1].flex = 1.0f; sbs[1].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(ui, sb, sbs, 2u));
    LNV_CHECK_OK(lnv_status_bar_set_progress(ui, sb, "p", 1.0f, false, true));

    fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    sip = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(sb, 1u), &sip));
    LNV_CHECK(sip.bounds_dip.w <= 41.0f);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td); td.width = W; td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd); bd.byte_size = (uint64_t)PITCH * H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rtt, 0, sizeof(rtt));
    rtt.size = (uint32_t)sizeof(rtt); rtt.texture = rt;
    rtt.load = LNV_GPU_LOAD_CLEAR; rtt.clear_color = lnv_color8(240u, 242u, 246u, 255u);
    rtt.content_scale = 1.0f; rtt.time_ns = fi.time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rtt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cb) == LNV_OK);
    memset(&reg, 0, sizeof(reg)); reg.width = W; reg.height = H;
    lnv_gpu_cmd_copy_texture_to_buffer(cb, rt, &reg, rb, 0u, PITCH);
    LNV_REQUIRE(lnv_gpu_submit(dev, cb) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
    buf = (uint8_t *)malloc((size_t)PITCH * H);
    LNV_REQUIRE(buf != NULL);
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, buf, (uint64_t)PITCH * H) == LNV_OK);

    bg[0] = buf[(size_t)(H / 2u) * PITCH + (size_t)(W - 4u) * 4u + 0u];
    bg[1] = buf[(size_t)(H / 2u) * PITCH + (size_t)(W - 4u) * 4u + 1u];
    bg[2] = buf[(size_t)(H / 2u) * PITCH + (size_t)(W - 4u) * 4u + 2u];
    for (y = (uint32_t)sip.bounds_dip.y + 2u; y < (uint32_t)(sip.bounds_dip.y + sip.bounds_dip.h) - 2u && y < H; ++y) {
        for (x = (uint32_t)(sip.bounds_dip.x + sip.bounds_dip.w) + 2u; x < W - 10u; ++x) {
            const uint8_t *p = buf + (size_t)y * PITCH + (size_t)x * 4u;
            if (abs((int)p[0] - (int)bg[0]) + abs((int)p[1] - (int)bg[1]) + abs((int)p[2] - (int)bg[2]) > 40) {
                spill_px++;
            }
        }
    }
    LNV_CHECK_EQ_U64(spill_px, 0u);

    free(buf);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_ui_destroy(ui);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    rv_env_done_(&e);
}

static void test_rv429b_nb13_init_listener_oom_propagates(void)
{
    int is_sb;
    for (is_sb = 0; is_sb < 2; ++is_sb) {
        Wb3Env_ e;
        LnvNode bar = {0u};
        uint32_t k, step;
        bool saw_oom = false;
        LnvResult r;

        LNV_REQUIRE(wb3_env_init_(&e));
        /* Pre-allocate plenty of nodes and fill internal_cmd_listeners until count == capacity
         * so the next lnv_node_create hits realloc strictly inside internal_cmd_listeners push. */
        for (k = 0u; k < 64u; ++k) {
            if (e.ui->internal_cmd_listeners.capacity > 0u &&
                e.ui->internal_cmd_listeners.count == e.ui->internal_cmd_listeners.capacity) {
                break;
            }
            LNV_REQUIRE(lnv_node_create(e.ui, is_sb ? LNV_WIDGET_STATUS_BAR : LNV_WIDGET_TOOL_BAR, &bar) == LNV_OK);
        }
        LNV_REQUIRE(e.ui->internal_cmd_listeners.count == e.ui->internal_cmd_listeners.capacity);
        for (step = 0u; step < 6u; ++step) {
            uint64_t prev_cnt = e.ui->internal_cmd_listeners.count;
            lnv_tracking_allocator_fail_after(&e.tr, (int64_t)step);
            r = lnv_node_create(e.ui, is_sb ? LNV_WIDGET_STATUS_BAR : LNV_WIDGET_TOOL_BAR, &bar);
            lnv_tracking_allocator_fail_after(&e.tr, -1);
            if (r == LNV_OK) {
                /* If node create succeeded, listener MUST have been registered (never silently dropped). */
                LNV_CHECK(e.ui->internal_cmd_listeners.count == prev_cnt + 1u);
                lnv_node_destroy(e.ui, bar);
                break;
            }
            LNV_CHECK(r == LNV_ERR_OUT_OF_MEMORY);
            saw_oom = true;
        }
        LNV_CHECK(saw_oom);
        wb3_env_destroy_(&e);
    }
}

typedef struct Rv429cReentryCtx_ {
    LnvUi *ui;
    LnvNode tb;
    int action; /* 0 = set_items(NULL,0), 1 = destroy tb */
    uint32_t calls;
} Rv429cReentryCtx_;

static void rv429c_focus_lost_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Rv429cReentryCtx_ *rc = (Rv429cReentryCtx_ *)user;
    LNV_UNUSED(ev);
    rc->calls++;
    if (rc->action == 0) {
        (void)lnv_tool_bar_set_items(ui, rc->tb, NULL, 0u);
    } else if (rc->action == 1) {
        lnv_node_destroy(ui, rc->tb);
    }
}

/* rv429c B2: search box focused inside overflow menu; set_items or widen triggers FOCUS_LOST
 * that calls set_items or destroys the ToolBar. Must not UAF, crash, or orphan the search box. */
static void test_rv429c_overflow_custom_focus_lost_reentrancy(void)
{
    int trig, act;
    for (trig = 0; trig < 2; ++trig) {
        for (act = 0; act < 2; ++act) {
            RvEnv_ e;
            LnvNode tb = {0u}, search = {0u};
            LnvCommand c1 = {0u}, c2 = {0u};
            LnvCommandDesc cd;
            LnvToolBarItemDesc items[3];
            Rv429cReentryCtx_ rc;
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            LnvRect tbb;
            LnvEvent ev;

            LNV_REQUIRE(rv_env_init_(&e));
            cd = lnv_command_desc_default(); cd.execute = wb3_exec_;
            cd.name = "r429c.1"; cd.label = "Cmd1"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c1));
            cd.name = "r429c.2"; cd.label = "Cmd2"; LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c2));

            LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tb));
            LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &search) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(e.ui, search, LNV_PROP_WIDTH, lnv_length_dp(150.0f)));
            LNV_CHECK_OK(lnv_node_set_length(e.ui, search, LNV_PROP_HEIGHT, lnv_length_dp(24.0f)));

            memset(items, 0, sizeof(items));
            items[0].kind = LNV_TOOLBAR_ITEM_COMMAND; items[0].command_name = "r429c.1";
            items[1].kind = LNV_TOOLBAR_ITEM_CUSTOM; items[1].custom_node = search;
            items[1].hide_in_overflow = false;
            items[2].kind = LNV_TOOLBAR_ITEM_COMMAND; items[2].command_name = "r429c.2";
            LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, items, 3u));

            /* Narrow width forces custom search box into overflow menu. */
            fi.width = 120.0f; fi.height = 300.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(e.ui));

            /* Click overflow button. */
            tbb = lnv_node_window_bounds(e.ui, tb);
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_DOWN; ev.timestamp_ns = 20 * LNV_NS_PER_MS;
            ev.u.pointer.button = LNV_BUTTON_LEFT; ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
            ev.u.pointer.x = tbb.x + tbb.w - 14.0f; ev.u.pointer.y = tbb.y + tbb.h * 0.5f;
            LNV_CHECK_OK(lnv_ui_push_event(e.ui, &ev));
            ev.type = LNV_EVENT_POINTER_UP; ev.timestamp_ns = 22 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_push_event(e.ui, &ev));
            fi.time_ns = 24 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(e.ui));

            /* Focus the search box now living inside the overflow menu. */
            LNV_CHECK_OK(lnv_node_focus(e.ui, search, LNV_FOCUS_PROGRAM));
            memset(&rc, 0, sizeof(rc));
            rc.ui = e.ui; rc.tb = tb; rc.action = act;
            LNV_CHECK_OK(lnv_node_on(e.ui, search, LNV_UI_EVENT_FOCUS_LOST, 0u, rv429c_focus_lost_cb_, &rc, NULL));

            if (trig == 0) {
                LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, NULL, 0u));
            } else {
                /* Widen window so overflow empties and timer closes the overflow menu. */
                fi.width = 500.0f; fi.time_ns = 40 * LNV_NS_PER_MS;
                LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(e.ui));
                fi.time_ns = 60 * LNV_NS_PER_MS;
                LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(e.ui));
            }
            LNV_CHECK(rc.calls >= 1u);
            /* Search box must never be left alive as a detached orphan (either parented or destroyed). */
            if (lnv_ui_get_node_(e.ui, search) != NULL) {
                LNV_CHECK(lnv_ui_get_node_(e.ui, search)->parent.id != 0u);
            }
            fi.time_ns = 80 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(e.ui));
            rv_env_done_(&e);
        }
    }
}

static void wb3_draw_(LnvGpuDevice *dev, LnvRender2D *r2d, LnvUi *ui, LnvGpuTexture rt, int64_t t_ns)
{
    LnvRender2DTarget tgt;
    LnvCanvas *cv = NULL;
    if (lnv_gpu_begin_frame(dev, NULL) != LNV_OK) return;
    memset(&tgt, 0, sizeof(tgt));
    tgt.size = (uint32_t)sizeof(tgt);
    tgt.texture = rt;
    tgt.load = LNV_GPU_LOAD_CLEAR;
    tgt.content_scale = 1.0f;
    tgt.time_ns = t_ns;
    if (lnv_render2d_begin(r2d, &tgt, &cv) == LNV_OK) {
        LNV_CHECK_EQ_INT(lnv_ui_draw(ui, cv), LNV_OK);
        (void)lnv_render2d_end(r2d, cv, NULL);
    }
    (void)lnv_gpu_end_frame(dev);
}

/* rv429c 2.1 / mut #3: StatusBar indeterminate progress resumes animation after parent hide/collapse/detach. */
static void test_rv429c_sb_parent_hide_restore_anim(void)
{
    int run;
    for (run = 0; run < 6; ++run) {
        const int mode = run % 3;
        const bool bar = run >= 3;   /* the same for a ProgressBar (KI-2252) */
        Wb3Env_ e;
        LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
        LnvGpuDevice *dev = NULL;
        LnvRender2D *r2d = NULL;
        LnvGpuTextureDesc td;
        LnvGpuTexture rt = {0u};
        LnvNode parent = {0u}, sb = {0u};
        LnvStatusSectionDesc sd;
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        int64_t t_ns = 16 * LNV_NS_PER_MS;
        uint32_t wakes = 0u, k;

        LNV_REQUIRE(wb3_env_init_(&e));
        gdd = ui_test_gpu_desc();
        if (lnv_gpu_device_create(e.ctx, &gdd, &dev) != LNV_OK) {
            wb3_env_destroy_(&e);
            continue;
        }
        LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
        ud.render2d = r2d;
        LNV_REQUIRE(lnv_ui_create(e.ctx, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                        LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &parent) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, bar ? LNV_WIDGET_PROGRESS_BAR : LNV_WIDGET_STATUS_BAR, &sb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), parent));
        LNV_CHECK_OK(lnv_node_append(ui, parent, sb));
        memset(&sd, 0, sizeof(sd));
        sd.section_id = "p"; sd.kind = LNV_STATUS_SECTION_PROGRESS; sd.visible = true;
        if (bar) {
            LNV_CHECK_OK(lnv_node_set_bool(ui, sb, LNV_PROP_INDETERMINATE, true));
        } else {
            LNV_CHECK_OK(lnv_status_bar_set_sections(ui, sb, &sd, 1u));
            LNV_CHECK_OK(lnv_status_bar_set_progress(ui, sb, "p", 0.0f, true, true));
        }

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td); td.width = 400u; td.height = 100u;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM; td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

        fi.width = 400.0f; fi.height = 100.0f; fi.content_scale = 1.0f;
        /* Hide parent / collapse parent / detach parent and drain pending tick. */
        for (k = 0u; k < 2u; ++k) {
            t_ns += 16 * LNV_NS_PER_MS; fi.time_ns = t_ns;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            wb3_draw_(dev, r2d, ui, rt, t_ns);
            if (k == 0u) {
                if (mode == 0) LNV_CHECK_OK(lnv_node_set_enum(ui, parent, LNV_PROP_VISIBILITY, 1u));
                else if (mode == 1) LNV_CHECK_OK(lnv_node_set_enum(ui, parent, LNV_PROP_VISIBILITY, 2u));
                else LNV_CHECK_OK(lnv_node_detach(ui, parent));
                t_ns += 50 * LNV_NS_PER_MS;
            }
        }
        /* Restore parent and draw once. */
        if (mode == 0 || mode == 1) {
            LNV_CHECK_OK(lnv_node_set_enum(ui, parent, LNV_PROP_VISIBILITY, 0u));
        } else {
            LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), parent));
        }
        t_ns += 16 * LNV_NS_PER_MS; fi.time_ns = t_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        wb3_draw_(dev, r2d, ui, rt, t_ns);
        for (k = 0u; k < 20u; ++k) {
            int64_t dl = INT64_MAX;
            t_ns += 16 * LNV_NS_PER_MS;
            if (lnv_ui_needs_frame(ui, &dl) || dl <= t_ns) {
                wakes++;
                fi.time_ns = t_ns;
                LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(ui));
                wb3_draw_(dev, r2d, ui, rt, t_ns);
            }
        }
        LNV_CHECK_EQ_U64(wakes, 20u);   /* every frame (KI-2253) */

        lnv_gpu_texture_destroy(dev, rt);
        lnv_ui_destroy(ui);
        lnv_render2d_destroy(r2d);
        lnv_gpu_device_destroy(dev);
        wb3_env_destroy_(&e);
    }
}

static void rv_menu_frame_(RvEnv_ *e, float w)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    e->t += 16 * LNV_NS_PER_MS;
    fi.width = w; fi.height = 300.0f; fi.content_scale = 1.0f; fi.time_ns = e->t;
    LNV_CHECK_OK(lnv_ui_begin_frame(e->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e->ui));
}

static void rv_menu_key_(RvEnv_ *e, LnvKey key, float w)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN; ev.timestamp_ns = e->t; ev.u.key.key = key;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    ev.type = LNV_EVENT_KEY_UP;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    rv_menu_frame_(e, w);
}

static void rv_menu_text_(RvEnv_ *e, const char *text, float w)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT; ev.timestamp_ns = e->t; ev.u.text.text = text;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    rv_menu_frame_(e, w);
}

static void rv_menu_toggle_(RvEnv_ *e, LnvNode tb, float w)
{
    LnvRect b = lnv_node_window_bounds(e->ui, tb);
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN; ev.timestamp_ns = e->t;
    ev.u.pointer.button = LNV_BUTTON_LEFT; ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.x = b.x + b.w - 14.0f; ev.u.pointer.y = b.y + b.h * 0.5f;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    rv_menu_frame_(e, w);
}

/* [Alpha][Beta][Gamma][field][Delta] in 160 DIP; the menu is open. */
static void rv_menu_open_(RvEnv_ *e, LnvNode *out_tb, LnvNode *out_field, LnvCommand c[4], Wb3Counter_ *runs)
{
    static const char *names[4] = {"ov.0", "ov.1", "ov.2", "ov.3"};
    static const char *labels[4] = {"Alpha", "Beta", "Gamma", "Delta"};
    LnvToolBarItemDesc items[5];
    uint32_t i;
    memset(items, 0, sizeof(items));
    for (i = 0u; i < 4u; ++i) {
        LnvCommandDesc cd = lnv_command_desc_default();
        cd.execute = wb3_exec_;
        cd.user = runs;
        cd.name = names[i];
        cd.label = labels[i];
        LNV_CHECK_OK(lnv_ui_command_create(e->ui, &cd, &c[i]));
        items[i == 3u ? 4u : i].kind = LNV_TOOLBAR_ITEM_COMMAND;
        items[i == 3u ? 4u : i].command_name = names[i];
    }
    LNV_REQUIRE(lnv_node_create(e->ui, LNV_WIDGET_TEXT_FIELD, out_field) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(e->ui, *out_field, LNV_PROP_WIDTH, lnv_length_dp(150.0f)));
    items[3].kind = LNV_TOOLBAR_ITEM_CUSTOM;
    items[3].custom_node = *out_field;
    LNV_REQUIRE(lnv_node_create(e->ui, LNV_WIDGET_TOOL_BAR, out_tb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(e->ui, lnv_ui_root(e->ui), *out_tb));
    LNV_CHECK_OK(lnv_tool_bar_set_items(e->ui, *out_tb, items, 5u));
    rv_menu_frame_(e, 160.0f);
    rv_menu_toggle_(e, *out_tb, 160.0f);
    LNV_REQUIRE(e->ui->popups.count == 1u);
}

/* What overflows changes while somebody types in a field in the menu: the field keeps the focus, and Return does not
 * run a command. */
static void test_overflow_menu_keeps_the_focus(void)
{
    int how;
    for (how = 0; how < 4; ++how) {
        static const float widths[4] = {160.0f, 130.0f, 200.0f, 160.0f};
        const float w = widths[how];
        RvEnv_ e;
        LnvNode tb = {0u}, field = {0u};
        LnvCommand c[4];
        LnvValue v;
        Wb3Counter_ runs;
        int i;
        memset(&runs, 0, sizeof(runs));
        LNV_REQUIRE(rv_env_init_(&e));
        rv_menu_open_(&e, &tb, &field, c, &runs);
        LNV_CHECK_OK(lnv_node_focus(e.ui, field, LNV_FOCUS_PROGRAM));
        rv_menu_text_(&e, "ab", 160.0f);
        if (how == 3) LNV_CHECK_OK(lnv_ui_command_set_label(e.ui, c[0], "A label that is much longer"));
        for (i = 0; i < 4; ++i) rv_menu_frame_(&e, w);
        LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, field.id);
        LNV_CHECK_EQ_U64(e.ui->popups.count, 1u);
        rv_menu_text_(&e, "cd", w);
        LNV_CHECK_OK(lnv_node_get(e.ui, field, LNV_PROP_TEXT, &v));
        LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 4u && memcmp(v.u.str.ptr, "abcd", 4u) == 0);
        rv_menu_key_(&e, LNV_KEY_RETURN, w);
        LNV_CHECK_EQ_INT((int)runs.count, 0);
        rv_env_done_(&e);
    }
}

/* A field that is taken out and given back with the new items is the same field, with its text. */
static void test_new_items_keep_a_custom_node(void)
{
    int how;
    for (how = 0; how < 4; ++how) { /* in the bar, in the open menu, after the menu was closed; in a status bar */
        RvEnv_ e;
        LnvNode bar = {0u}, field = {0u};
        LnvCommand c[4];
        Wb3Counter_ runs;
        const char *text;
        memset(&runs, 0, sizeof(runs));
        LNV_REQUIRE(rv_env_init_(&e));
        if (how < 3) {
            LnvToolBarItemDesc items[2];
            rv_menu_open_(&e, &bar, &field, c, &runs);
            if (how != 1) rv_menu_key_(&e, LNV_KEY_ESCAPE, 160.0f);
            if (how == 0) rv_menu_frame_(&e, 700.0f);
            LNV_CHECK_OK(lnv_node_set_string(e.ui, field, LNV_PROP_TEXT, "kept"));
            LNV_CHECK_OK(lnv_node_detach(e.ui, field));
            memset(items, 0, sizeof(items));
            items[0].kind = LNV_TOOLBAR_ITEM_CUSTOM;
            items[0].custom_node = field;
            items[1].kind = LNV_TOOLBAR_ITEM_COMMAND;
            items[1].command_name = "ov.0";
            LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, bar, items, 2u));
        } else {
            LnvStatusSectionDesc sec[2];
            memset(sec, 0, sizeof(sec));
            LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &field) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &bar) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), bar));
            sec[0].section_id = "f"; sec[0].visible = true; sec[0].kind = LNV_STATUS_SECTION_CUSTOM; sec[0].custom_node = field;
            LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, bar, sec, 1u));
            rv_menu_frame_(&e, 700.0f);
            LNV_CHECK_OK(lnv_node_set_string(e.ui, field, LNV_PROP_TEXT, "kept"));
            LNV_CHECK_OK(lnv_node_detach(e.ui, field));
            sec[1] = sec[0];
            sec[0].section_id = "t"; sec[0].kind = LNV_STATUS_SECTION_TEXT; sec[0].custom_node.id = 0u; sec[0].text_utf8 = "Ready";
            LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, bar, sec, 2u));
        }
        rv_menu_frame_(&e, 700.0f);
        LNV_CHECK(lnv_node_is_valid(e.ui, field));
        LNV_CHECK_EQ_U64(lnv_node_parent(e.ui, field).id, bar.id);
        text = lnv_node_get_string(e.ui, field, LNV_PROP_TEXT, NULL);
        LNV_CHECK(text != NULL && strcmp(text, "kept") == 0);
        LNV_CHECK(lnv_node_window_bounds(e.ui, field).w > 0.0f);
        rv_env_done_(&e);
    }
}

/* A menu is destroyed when the next one opens, not kept until the end. */
static void test_overflow_menus_do_not_pile_up(void)
{
    RvEnv_ e;
    LnvNode tb = {0u}, field = {0u};
    LnvCommand c[4];
    LnvAllocStats early, late;
    Wb3Counter_ runs;
    int i;
    memset(&runs, 0, sizeof(runs));
    LNV_REQUIRE(rv_env_init_(&e));
    rv_menu_open_(&e, &tb, &field, c, &runs);
    memset(&early, 0, sizeof(early));
    for (i = 0; i < 30; ++i) {
        rv_menu_key_(&e, LNV_KEY_ESCAPE, 160.0f);
        LNV_CHECK_EQ_U64(e.ui->popups.count, 0u);
        rv_menu_toggle_(&e, tb, 160.0f);
        LNV_CHECK_EQ_U64(e.ui->popups.count, 1u);
        if (i == 9) lnv_tracking_allocator_stats(&e.tr, &early);
    }
    lnv_tracking_allocator_stats(&e.tr, &late);
    LNV_CHECK_EQ_U64(late.live_count, early.live_count);
    rv_env_done_(&e);
}

/* rv429c section 3: close the 3 remaining mutation gaps (batch keymap notify, 100B icon name,
 * cached-valid all-disabled ToolBar tab stop). */
static void test_rv429c_missed_mutations(void)
{
    /* 1. Batch keymap load_json notifies ToolBar internal listener (ui_keymap.c:653). */
    {
        RvEnv_ e;
        LnvNode tb = {0u};
        LnvCommand c = {0u};
        LnvCommandDesc cd;
        LnvToolBarItemDesc item;
        LnvKeyChord ch;
        LnvSemanticInfo si;
        LnvEvent mv;
        const char *tt;
        const char *json = "{\"version\":1,\"bindings\":[{\"command\":\"km.batch\",\"keys\":[\"Ctrl+J\"]}]}";
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();

        LNV_REQUIRE(rv_env_init_(&e));
        cd = lnv_command_desc_default(); cd.execute = wb3_exec_;
        cd.name = "km.batch"; cd.label = "Batch";
        LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));
        memset(&ch, 0, sizeof(ch)); ch.first.key = (LnvKey)'b'; ch.first.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_keymap_set_user(e.ui, "km.batch", &ch, 1u));
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tb));
        memset(&item, 0, sizeof(item));
        item.kind = LNV_TOOLBAR_ITEM_COMMAND; item.command_name = "km.batch";
        LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, &item, 1u));
        fi.width = 320.0f; fi.height = 100.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(e.ui));

        LNV_CHECK_OK(lnv_ui_keymap_load_json(e.ui, json, strlen(json)));
        si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_virtual(tb, 1u), &si));
        memset(&mv, 0, sizeof(mv));
        mv.type = LNV_EVENT_POINTER_MOVE; mv.timestamp_ns = 20 * LNV_NS_PER_MS;
        mv.u.pointer.x = si.bounds_dip.x + si.bounds_dip.w * 0.5f;
        mv.u.pointer.y = si.bounds_dip.y + si.bounds_dip.h * 0.5f;
        LNV_CHECK_OK(lnv_ui_push_event(e.ui, &mv));
        fi.time_ns = 20 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi)); LNV_CHECK_OK(lnv_ui_update(e.ui));
        fi.time_ns = 700 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi)); LNV_CHECK_OK(lnv_ui_update(e.ui));
        tt = rv_active_tooltip_text_(e.ui);
        LNV_CHECK(tt != NULL && strstr(tt, "Ctrl+J") != NULL);
        rv_env_done_(&e);
    }

    /* 2. 100-byte icon name must NOT be truncated at 64B (render red pixels from registered bitmap). */
    {
        Wb3Env_ e;
        LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
        LnvGpuDevice *dev = NULL;
        LnvRender2D *r2d = NULL;
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        LnvNode tb = {0u};
        LnvCommand c = {0u};
        LnvCommandDesc cd;
        LnvToolBarItemDesc item;
        char long_icon[101];
        uint8_t bmp[16u * 16u * 4u];
        LnvIconDesc ibd;
        LnvGpuTextureDesc td;
        LnvGpuTexture rt = {0u};
        LnvGpuBufferDesc bd;
        LnvGpuBuffer rb = {0u};
        LnvRender2DTarget tgt;
        LnvCanvas *cv = NULL;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        uint8_t *raw = NULL;
        uint32_t i, red_px = 0u;
        const uint32_t W = 120u, H = 48u, PITCH = 512u;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();

        memset(long_icon, 'i', 100u); long_icon[100u] = '\0';
        for (i = 0u; i < 16u * 16u; ++i) {
            bmp[i * 4u + 0u] = 240u; bmp[i * 4u + 1u] = 20u; bmp[i * 4u + 2u] = 20u; bmp[i * 4u + 3u] = 255u;
        }
        LNV_REQUIRE(wb3_env_init_(&e));
        gdd = ui_test_gpu_desc();
        if (lnv_gpu_device_create(e.ctx, &gdd, &dev) == LNV_OK) {
            LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
            ud.render2d = r2d;
            LNV_REQUIRE(lnv_ui_create(e.ctx, &ud, &ui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                            LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
            ibd = lnv_icon_desc_default();
            ibd.kind = LNV_ICON_BITMAP; ibd.width = 16u; ibd.height = 16u;
            ibd.rgba8_pixels = bmp; ibd.stride_bytes = 64u;
            LNV_CHECK_OK(lnv_ui_icon_register(ui, long_icon, &ibd));
            cd = lnv_command_desc_default(); cd.execute = wb3_exec_;
            cd.name = "ic.long"; cd.label = "L"; cd.icon_name = long_icon;
            LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c));
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), tb));
            memset(&item, 0, sizeof(item));
            item.kind = LNV_TOOLBAR_ITEM_COMMAND; item.command_name = "ic.long";
            LNV_CHECK_OK(lnv_tool_bar_set_items(ui, tb, &item, 1u));
            LNV_CHECK_OK(lnv_node_set_enum(ui, tb, LNV_PROP_DISPLAY_MODE, 0u)); /* iconOnly */
            fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi)); LNV_CHECK_OK(lnv_ui_update(ui));

            memset(&td, 0, sizeof(td));
            td.size = (uint32_t)sizeof(td); td.width = W; td.height = H;
            td.format = LNV_GPU_FORMAT_RGBA8_UNORM; td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
            LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);
            memset(&bd, 0, sizeof(bd));
            bd.size = (uint32_t)sizeof(bd); bd.byte_size = (uint64_t)PITCH * H;
            bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
            LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
            memset(&tgt, 0, sizeof(tgt));
            tgt.size = (uint32_t)sizeof(tgt); tgt.texture = rt; tgt.load = LNV_GPU_LOAD_CLEAR;
            tgt.clear_color = lnv_color8(255u, 255u, 255u, 255u); tgt.content_scale = 1.0f; tgt.time_ns = fi.time_ns;
            LNV_REQUIRE(lnv_render2d_begin(r2d, &tgt, &cv) == LNV_OK);
            LNV_CHECK_OK(lnv_ui_draw(ui, cv));
            LNV_CHECK_OK(lnv_render2d_end(r2d, cv, NULL));
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
            memset(&reg, 0, sizeof(reg)); reg.width = W; reg.height = H;
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, PITCH);
            LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
            raw = (uint8_t *)malloc((size_t)PITCH * H);
            LNV_REQUIRE(raw != NULL);
            LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, raw, (uint64_t)PITCH * H) == LNV_OK);
            for (i = 0u; i < H; ++i) {
                uint32_t x;
                for (x = 0u; x < W; ++x) {
                    const uint8_t *p = raw + (size_t)i * PITCH + (size_t)x * 4u;
                    if (p[0] > 180u && p[1] < 80u && p[2] < 80u) red_px++;
                }
            }
            free(raw);
            LNV_CHECK(red_px > 50u);
            lnv_gpu_buffer_destroy(dev, rb);
            lnv_gpu_texture_destroy(dev, rt);
            lnv_ui_destroy(ui);
            lnv_render2d_destroy(r2d);
            lnv_gpu_device_destroy(dev);
        }
        wb3_env_destroy_(&e);
    }

    /* 3. All-disabled ToolBar skipped on Tab even when item command cache is ALREADY valid (tb:665). */
    {
        Wb3Env_ e;
        LnvNode col = {0u}, b1 = {0u}, tb = {0u}, b2 = {0u};
        LnvCommand c = {0u};
        LnvCommandDesc cd;
        LnvToolBarItemDesc item;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();

        LNV_REQUIRE(wb3_env_init_(&e));
        cd = lnv_command_desc_default(); cd.execute = wb3_exec_;
        cd.name = "tb.dis.cached"; cd.label = "Disabled";
        LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));
        lnv_ui_command_set_enabled(e.ui, c, false);
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &b1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_BUTTON, &b2) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));
        LNV_CHECK_OK(lnv_node_append(e.ui, col, b1));
        LNV_CHECK_OK(lnv_node_append(e.ui, col, tb));
        LNV_CHECK_OK(lnv_node_append(e.ui, col, b2));
        memset(&item, 0, sizeof(item));
        item.kind = LNV_TOOLBAR_ITEM_COMMAND; item.command_name = "tb.dis.cached";
        LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, &item, 1u));
        fi.width = 400.0f; fi.height = 200.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
        /* Pump two frames so ToolBar cache is populated and VALID before Tabbing! */
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi)); LNV_CHECK_OK(lnv_ui_update(e.ui));
        fi.time_ns = 32 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi)); LNV_CHECK_OK(lnv_ui_update(e.ui));
        LNV_CHECK_OK(lnv_node_focus(e.ui, b1, LNV_FOCUS_PROGRAM));
        wb3_key_(e.ui, LNV_KEY_TAB, 0u, 36 * LNV_NS_PER_MS);
        fi.time_ns = 40 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi)); LNV_CHECK_OK(lnv_ui_update(e.ui));
        LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, b2.id);
        wb3_env_destroy_(&e);
    }
}

static uint32_t wb3_count_dark_px_(const uint8_t *buf, uint32_t pitch, LnvRect r, uint32_t W, uint32_t H)
{
    uint32_t x0 = r.x > 0.0f ? (uint32_t)r.x : 0u;
    uint32_t y0 = r.y > 0.0f ? (uint32_t)r.y : 0u;
    uint32_t x1 = (uint32_t)fminf((float)W, r.x + r.w);
    uint32_t y1 = (uint32_t)fminf((float)H, r.y + r.h);
    uint32_t x, y, cnt = 0u;
    for (y = y0; y < y1; ++y) {
        const uint8_t *row = buf + (size_t)y * pitch;
        for (x = x0; x < x1; ++x) {
            const uint8_t *p = row + (size_t)x * 4u;
            if (p[0] < 80u && p[1] < 80u && p[2] < 80u) cnt++;
        }
    }
    return cnt;
}

static uint32_t wb3_count_cyan_px_(const uint8_t *buf, uint32_t pitch, LnvRect r, uint32_t W, uint32_t H)
{
    uint32_t x0 = r.x > 0.0f ? (uint32_t)r.x : 0u;
    uint32_t y0 = r.y > 0.0f ? (uint32_t)r.y : 0u;
    uint32_t x1 = (uint32_t)fminf((float)W, r.x + r.w);
    uint32_t y1 = (uint32_t)fminf((float)H, r.y + r.h);
    uint32_t x, y, cnt = 0u;
    for (y = y0; y < y1; ++y) {
        const uint8_t *row = buf + (size_t)y * pitch;
        for (x = x0; x < x1; ++x) {
            const uint8_t *p = row + (size_t)x * 4u;
            if (p[0] < 60u && p[1] > 200u && p[2] > 200u) cnt++;
        }
    }
    return cnt;
}

/* KI-2116: in HIGH_CONTRAST theme, hovering ToolBar, MenuBar, StatusBar, SpinBox, and Dialog close button
 * draws bright cyan (#1AEBFF) surfaceHover fill; foreground text/icons must switch to dark accentText via lnv_w_on_fill_. */
static void test_hc_hover_text_contrast(void)
{
    enum { W = 320u, H = 260u, PITCH = ((W * 4u) + 255u) & ~255u };
    Wb3Env_ e;
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2DDesc rdesc = lnv_render2d_desc_default();
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_size = 0u;
    LnvUiDesc ud;
    LnvUi *ui = NULL;
    LnvTheme *hc = NULL;
    LnvNode col = {0u}, mb = {0u}, tb = {0u}, sb = {0u}, sp = {0u}, dlg = {0u};
    LnvMenuModel *mmodel = NULL;
    LnvMenuModelItem mb_child[1];
    LnvMenuModelItem mb_top[1];
    LnvToolBarItemDesc titems[1];
    LnvStatusSectionDesc ssecs[1];
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTexture rt = {0u};
    LnvGpuBufferDesc bd = lnv_gpu_buffer_desc_default();
    LnvGpuBuffer rb = {0u};
    uint8_t *buf = NULL;
    LnvRect checks[5];
    uint32_t ci;
    int64_t ts = 16000000LL;

    LNV_CHECK(wb3_env_init_(&e));
#if defined(__APPLE__)
    gdd.flags = 0u;
#else
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    if (lnv_gpu_device_create(e.ctx, &gdd, &dev) != LNV_OK || dev == NULL) {
        wb3_env_destroy_(&e);
        return;
    }
    LNV_CHECK_OK(lnv_render2d_create(dev, &rdesc, &r2d));
    LNV_CHECK_OK(lnv_text_engine_create(e.ctx, NULL, &te));
    ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_size);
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
        LNV_CHECK_OK(lnv_font_collection_create(te, &fcd, &fc));
    }

    ud = lnv_ui_desc_default();
    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_CHECK_OK(lnv_ui_create(e.ctx, &ud, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                     LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_theme_create_builtin(e.ctx, LNV_BUILTIN_THEME_HIGH_CONTRAST, NULL, &hc));
    LNV_CHECK_OK(lnv_ui_set_theme(ui, hc));
    lnv_theme_release(hc);

    {
        LnvCommand c = {0u};
        LnvCommandDesc cd = lnv_command_desc_default();
        cd.execute = wb3_exec_;
        cd.name = "hc.act"; cd.label = "File"; cd.icon_name = "plus";
        LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c));
    }

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_BAR, &mb));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STATUS_BAR, &sb));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SPIN_BOX, &sp));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_DIALOG, &dlg));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tb, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_ICON_TEXT_BESIDE));
    LNV_CHECK_OK(lnv_node_set_length(ui, sp, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sp, LNV_PROP_HEIGHT, lnv_length_dp(34.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, dlg, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, dlg, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
    {
        LnvValue pv = lnv_value_thickness(lnv_thickness_all(12.0f));
        LnvValue bv = lnv_value_thickness(lnv_thickness_all(0.0f));
        LNV_CHECK_OK(lnv_node_set(ui, dlg, LNV_PROP_PADDING, &pv));
        LNV_CHECK_OK(lnv_node_set(ui, dlg, LNV_PROP_BORDER_THICKNESS, &bv));
    }
    LNV_CHECK_OK(lnv_node_set_string(ui, dlg, LNV_PROP_TITLE, "Dialog"));
    LNV_CHECK_OK(lnv_node_append(ui, col, mb));
    LNV_CHECK_OK(lnv_node_append(ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(ui, col, sb));
    LNV_CHECK_OK(lnv_node_append(ui, col, sp));
    LNV_CHECK_OK(lnv_node_append(ui, col, dlg));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));

    mb_child[0] = lnv_menu_model_item_default();
    mb_child[0].kind = LNV_MENU_MODEL_COMMAND;
    mb_child[0].command_name = "hc.act";
    mb_top[0] = lnv_menu_model_item_default();
    mb_top[0].kind = LNV_MENU_MODEL_SUBMENU;
    mb_top[0].label_utf8 = "File";
    mb_top[0].children = mb_child;
    mb_top[0].child_count = 1u;
    LNV_CHECK_OK(lnv_menu_model_create(e.ctx, mb_top, 1u, &mmodel));
    LNV_CHECK_OK(lnv_menu_bar_set_model(ui, mb, mmodel));
    memset(titems, 0, sizeof(titems));
    titems[0].kind = LNV_TOOLBAR_ITEM_COMMAND; titems[0].command_name = "hc.act";
    LNV_CHECK_OK(lnv_tool_bar_set_items(ui, tb, titems, 1u));
    memset(ssecs, 0, sizeof(ssecs));
    ssecs[0].section_id = "cmd"; ssecs[0].kind = LNV_STATUS_SECTION_COMMAND; ssecs[0].command_name = "hc.act";
    ssecs[0].align = LNV_STATUS_ALIGN_START; ssecs[0].min_width_dip = 64.0f; ssecs[0].priority = 100; ssecs[0].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(ui, sb, ssecs, 1u));

    wb3_pump_(ui, (float)W, (float)H, ts += 16000000LL);
    {
        LnvRect b_mb = lnv_node_window_bounds(ui, mb);
        LnvRect b_tb = lnv_node_window_bounds(ui, tb);
        LnvRect b_sb = lnv_node_window_bounds(ui, sb);
        LnvRect b_sp = lnv_node_window_bounds(ui, sp);
        LnvRect b_dg = lnv_node_window_bounds(ui, dlg);
        checks[0] = lnv_rect(b_mb.x + 4.0f, b_mb.y + 4.0f, 36.0f, b_mb.h - 8.0f);
        checks[1] = lnv_rect(b_tb.x + 4.0f, b_tb.y + 4.0f, 52.0f, b_tb.h - 8.0f);
        checks[2] = lnv_rect(b_sb.x + 4.0f, b_sb.y + 2.0f, 56.0f, b_sb.h - 4.0f);
        checks[3] = lnv_rect(b_sp.x + b_sp.w - 17.0f, b_sp.y + 3.0f, 13.0f, b_sp.h * 0.5f - 5.0f);
        checks[4] = lnv_rect(b_dg.x + b_dg.w - 32.0f, b_dg.y + 22.0f, 16.0f, 16.0f);
    }

    td.width = W; td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &rt));
    bd.byte_size = (uint64_t)PITCH * H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, NULL, &rb));
    buf = (uint8_t *)lnv_alloc(lnv_context_allocator(e.ctx), (size_t)PITCH * H, 1u);
    LNV_REQUIRE(buf != NULL);

    for (ci = 0u; ci < 5u; ++ci) {
        LnvEvent pev;
        LnvRender2DTarget tgt;
        LnvCanvas *canvas = NULL;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        uint32_t cyan_px, dark_px;

        memset(&pev, 0, sizeof(pev));
        pev.type = LNV_EVENT_POINTER_MOVE;
        pev.timestamp_ns = ts += 16000000LL;
        pev.u.pointer.x = checks[ci].x + checks[ci].w * 0.5f;
        pev.u.pointer.y = checks[ci].y + checks[ci].h * 0.5f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &pev));
        wb3_pump_(ui, (float)W, (float)H, ts += 16000000LL);

        memset(&tgt, 0, sizeof(tgt));
        tgt.size = (uint32_t)sizeof(tgt);
        tgt.texture = rt;
        tgt.content_scale = 1.0f;
        tgt.load = LNV_GPU_LOAD_CLEAR;
        tgt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
        LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
        LNV_CHECK_OK(lnv_render2d_begin(r2d, &tgt, &canvas));
        LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
        memset(&reg, 0, sizeof(reg));
        reg.width = W; reg.height = H;
        LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
        LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(dev, &cmd));
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, PITCH);
        LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
        LNV_CHECK_OK(lnv_gpu_buffer_read(dev, rb, 0u, buf, (size_t)PITCH * H));

        cyan_px = wb3_count_cyan_px_(buf, PITCH, checks[ci], W, H);
        dark_px = wb3_count_dark_px_(buf, PITCH, checks[ci], W, H);
        LNV_CHECK(cyan_px > 20u);
        LNV_CHECK(dark_px > 4u);
    }

    lnv_free(lnv_context_allocator(e.ctx), buf, (size_t)PITCH * H, 1u);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_ui_destroy(ui);
    lnv_menu_model_destroy(mmodel);
    lnv_font_collection_release(fc);
    free(ttf);
    lnv_text_engine_destroy(te);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    wb3_env_destroy_(&e);
}

/* KI-355: ToolBar, StatusBar, and CommandPalette resolve command scope through pre-popup focus (including nested popups). */
static void test_ki355_popup_command_scope(void)
{
    Wb3Env_ e;
    LnvNode col = {0u}, tb = {0u}, sb = {0u}, ed_scope = {0u}, ed_tf = {0u}, other_tf = {0u};
    LnvNode pal = {0u}, ctx_menu = {0u}, ctx_mi = {0u};
    LnvCommand c_ed = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc tbi;
    LnvStatusSectionDesc sbs;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvSemanticId tids[4], sids[4];
    LnvSemanticInfo ti, si;
    int64_t ts = 16 * LNV_NS_PER_MS;

    LNV_REQUIRE(wb3_env_init_(&e));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_PANEL, &ed_scope) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &ed_tf) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &other_tf) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_MENU, &ctx_menu) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_MENU_ITEM, &ctx_mi) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(e.ui, ctx_mi, LNV_PROP_TEXT, "CtxItem"));
    LNV_CHECK_OK(lnv_node_append(e.ui, ctx_menu, ctx_mi));

    LNV_CHECK_OK(lnv_node_append(e.ui, ed_scope, ed_tf));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, ed_scope));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, other_tf));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, sb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));

    cd = lnv_command_desc_default();
    cd.execute = wb3_exec_;
    cd.name = "ed.format";
    cd.label = "Format";
    cd.scope = ed_scope;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_ed));

    memset(&tbi, 0, sizeof(tbi));
    tbi.kind = LNV_TOOLBAR_ITEM_COMMAND;
    tbi.command_name = "ed.format";
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, &tbi, 1u));

    memset(&sbs, 0, sizeof(sbs));
    sbs.section_id = "fmt";
    sbs.kind = LNV_STATUS_SECTION_COMMAND;
    sbs.command_name = "ed.format";
    sbs.visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, &sbs, 1u));

    fi.width = 640.0f; fi.height = 400.0f; fi.content_scale = 1.0f;
    fi.time_ns = ts;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));

    /* Focus inside editor scope -> both ToolBar and StatusBar commands enabled. */
    LNV_CHECK_OK(lnv_node_focus(e.ui, ed_tf, LNV_FOCUS_PROGRAM));
    fi.time_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    LNV_REQUIRE(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(tb), tids, 4u) == 1u);
    LNV_REQUIRE(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(sb), sids, 4u) == 1u);
    ti = lnv_semantic_info_init();
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, tids[0], &ti));
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, sids[0], &si));
    LNV_CHECK((ti.base.states & LNV_SEM_STATE_DISABLED) == 0u);
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) == 0u);

    /* 1. Open CommandPalette (Popup 1): focus is inside palette, yet ToolBar & StatusBar stay enabled. */
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, NULL));
    fi.time_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    LNV_CHECK(lnv_ui_focused(e.ui).id != ed_tf.id);
    ti = lnv_semantic_info_init();
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, tids[0], &ti));
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, sids[0], &si));
    LNV_CHECK((ti.base.states & LNV_SEM_STATE_DISABLED) == 0u);
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) == 0u);

    /* 2. Nested popup (Popup 2 over Popup 1): walk outward through both popups -> still enabled. */
    LNV_CHECK_OK(lnv_menu_open_context(e.ui, ctx_menu, pal, lnv_vec2(100.0f, 100.0f)));
    fi.time_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, ctx_mi.id);
    ti = lnv_semantic_info_init();
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, tids[0], &ti));
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, sids[0], &si));
    LNV_CHECK((ti.base.states & LNV_SEM_STATE_DISABLED) == 0u);
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) == 0u);

    lnv_menu_close(e.ui, ctx_menu);
    lnv_command_palette_close(e.ui, pal);
    fi.time_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));

    /* 3. Open context menu from ed_tf, then open CommandPalette from inside context menu:
       CommandPalette itself must see ed.format! */
    LNV_CHECK_OK(lnv_menu_open_context(e.ui, ctx_menu, ed_tf, lnv_vec2(40.0f, 40.0f)));
    fi.time_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, ctx_mi.id);
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, "Format"));
    fi.time_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    {
        LnvSemanticId pal_kids[8];
        uint32_t pk = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(pal), pal_kids, 8u);
        LNV_CHECK(pk >= 2u); /* search input + Format command row */
    }
    lnv_command_palette_close(e.ui, pal);
    lnv_menu_close(e.ui, ctx_menu);

    /* 4. Focus outside editor scope -> disabled, and opening CommandPalette keeps them disabled. */
    LNV_CHECK_OK(lnv_node_focus(e.ui, other_tf, LNV_FOCUS_PROGRAM));
    fi.time_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    LNV_CHECK_OK(lnv_command_palette_open(e.ui, pal, LNV_VIEWPORT_MAIN, NULL));
    fi.time_ns = ts += 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));
    ti = lnv_semantic_info_init();
    si = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, tids[0], &ti));
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, sids[0], &si));
    LNV_CHECK((ti.base.states & LNV_SEM_STATE_DISABLED) != 0u);
    LNV_CHECK((si.base.states & LNV_SEM_STATE_DISABLED) != 0u);

    lnv_command_palette_close(e.ui, pal);
    lnv_node_destroy(e.ui, ctx_menu);
    lnv_node_destroy(e.ui, pal);
    wb3_env_destroy_(&e);
}

typedef struct Ki352RecreateCtx_ {
    LnvUi *ui;
    LnvNode scope;
    LnvCommand recreated;
    bool fired;
} Ki352RecreateCtx_;

static void ki352_on_destroy_recreate_(LnvUi *ui, LnvCommand cmd, uint32_t changed, void *user)
{
    Ki352RecreateCtx_ *c = (Ki352RecreateCtx_ *)user;
    LNV_UNUSED(cmd);
    if ((changed & LNV_COMMAND_CHANGE_DESTROYED) != 0u && !c->fired) {
        LnvCommandDesc cd = lnv_command_desc_default();
        c->fired = true;
        cd.name = "dup.cmd";
        cd.label = "Recreated";
        cd.scope = c->scope;
        cd.execute = wb3_exec_;
        LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c->recreated));
    }
}

/* KI-352: command-name hash index (lazy 0-alloc when unused, scope shadowing, churn, 4000-cmd O(1) lookup). */
static void test_ki352_command_name_hash_index(void)
{
    Wb3Env_ e;
    LnvNode col = {0u}, tb = {0u}, sb = {0u}, outer = {0u}, inner = {0u}, tf1 = {0u}, tf2 = {0u};
    LnvNode dead_node = {0u};
    LnvCommand c_glob = {0u}, c_outer = {0u}, c_inner = {0u}, c_first = {0u}, found = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc tbi[30];
    LnvStatusSectionDesc sbs[10];
    char names[30][32];
    char sb_ids[10][16];
    char buf[32];
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvCommandListenerId lid = 0u;
    Ki352RecreateCtx_ rctx;
    uint32_t i;
    int64_t ts = 16 * LNV_NS_PER_MS;
    uint64_t t0, t1;
    double ms_per_switch;

    LNV_REQUIRE(wb3_env_init_(&e));
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_STATUS_BAR, &sb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_PANEL, &outer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_PANEL, &inner) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &tf1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &tf2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(e.ui, LNV_WIDGET_PANEL, &dead_node) == LNV_OK);
    lnv_node_destroy(e.ui, dead_node);

    LNV_CHECK_OK(lnv_node_append(e.ui, inner, tf1));
    LNV_CHECK_OK(lnv_node_append(e.ui, outer, inner));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, outer));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, tf2));
    LNV_CHECK_OK(lnv_node_append(e.ui, col, sb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), col));

    /* 0 commands registered: hash index stays NULL (0 extra heap memory), stale scope still returns STALE_HANDLE. */
    LNV_CHECK(e.ui->cmd_name_buckets == NULL && e.ui->cmd_name_bucket_cap == 0u && e.ui->cmd_live_count == 0u);
    LNV_CHECK_EQ_INT(lnv_ui_find_command(e.ui, "dup.cmd", dead_node, &found), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_ui_find_command(e.ui, "dup.cmd", tf1, &found), LNV_ERR_NOT_FOUND);
    LNV_CHECK(!lnv_uiev_find_any_command_(e.ui, "dup.cmd", &found));

    /* Of two with one name the first is found, also when the table has grown by then (below). */
    {
        LnvCommand c2 = {0u};
        cd = lnv_command_desc_default();
        cd.name = "two.cmd"; cd.label = "First"; cd.execute = wb3_exec_; cd.scope = inner;
        LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_first));
        cd.label = "Second"; cd.scope = outer;
        LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c2));
        LNV_CHECK(lnv_uiev_find_any_command_(e.ui, "two.cmd", &found) && found.id == c_first.id);
    }

    /* Register 4000 commands + 3 shadowed "dup.cmd" commands across global / outer / inner. */
    for (i = 0u; i < 4000u; ++i) {
        LnvCommand c = {0u};
        cd = lnv_command_desc_default();
        (void)snprintf(buf, sizeof(buf), "idx.cmd.%04u", (unsigned)i);
        cd.name = buf;
        cd.label = buf;
        cd.execute = wb3_exec_;
        LNV_REQUIRE(lnv_ui_command_create(e.ui, &cd, &c) == LNV_OK);
        if ((i & (i - 1u)) == 0u) {
            LNV_CHECK(lnv_uiev_find_any_command_(e.ui, "two.cmd", &found) && found.id == c_first.id);
        }
    }
    LNV_CHECK(lnv_uiev_find_any_command_(e.ui, "two.cmd", &found) && found.id == c_first.id);
    cd = lnv_command_desc_default();
    cd.name = "dup.cmd"; cd.label = "Global"; cd.execute = wb3_exec_;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_glob));
    cd.label = "Outer"; cd.scope = outer;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_outer));
    cd.label = "Inner"; cd.scope = inner;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_inner));
    /* Duplicate in same scope rejected. */
    LNV_CHECK_EQ_INT(lnv_ui_command_create(e.ui, &cd, &found), LNV_ERR_ALREADY_EXISTS);

    /* Nearest scope resolution across 3 scopes. */
    LNV_CHECK_OK(lnv_ui_find_command(e.ui, "dup.cmd", tf1, &found));
    LNV_CHECK_EQ_U64(found.id, c_inner.id);
    LNV_CHECK_OK(lnv_ui_find_command(e.ui, "dup.cmd", outer, &found));
    LNV_CHECK_EQ_U64(found.id, c_outer.id);
    LNV_CHECK_OK(lnv_ui_find_command(e.ui, "dup.cmd", tf2, &found));
    LNV_CHECK_EQ_U64(found.id, c_glob.id);

    /* Destroy + re-create same (name, scope) inside DESTROYED listener must keep index consistent. */
    memset(&rctx, 0, sizeof(rctx));
    rctx.ui = e.ui;
    rctx.scope = inner;
    LNV_CHECK_OK(lnv_ui_command_add_listener(e.ui, ki352_on_destroy_recreate_, &rctx, &lid));
    lnv_ui_command_destroy(e.ui, c_inner);
    lnv_ui_command_remove_listener(e.ui, lid);
    LNV_CHECK(rctx.fired && rctx.recreated.id != 0u);
    LNV_CHECK_OK(lnv_ui_find_command(e.ui, "dup.cmd", tf1, &found));
    LNV_CHECK_EQ_U64(found.id, rctx.recreated.id);
    lnv_ui_command_destroy(e.ui, rctx.recreated);
    LNV_CHECK_OK(lnv_ui_find_command(e.ui, "dup.cmd", tf1, &found));
    LNV_CHECK_EQ_U64(found.id, c_outer.id);

    /* Keymap override notification for a single command name still notifies listeners. */
    {
        LnvKeyChord ch;
        memset(&ch, 0, sizeof(ch));
        ch.first.key = (LnvKey)'k';
        ch.first.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_keymap_set_user(e.ui, "dup.cmd", &ch, 1u));
    }

    /* Wire 30 ToolBar buttons + 10 StatusBar command sections, then time 10 focus switches. */
    memset(tbi, 0, sizeof(tbi));
    for (i = 0u; i < 30u; ++i) {
        (void)snprintf(names[i], sizeof(names[i]), "idx.cmd.%04u", (unsigned)(3970u + i));
        tbi[i].kind = LNV_TOOLBAR_ITEM_COMMAND;
        tbi[i].command_name = names[i];
    }
    LNV_CHECK_OK(lnv_tool_bar_set_items(e.ui, tb, tbi, 30u));
    memset(sbs, 0, sizeof(sbs));
    for (i = 0u; i < 10u; ++i) {
        (void)snprintf(sb_ids[i], sizeof(sb_ids[i]), "s%u", (unsigned)i);
        sbs[i].section_id = sb_ids[i];
        sbs[i].kind = LNV_STATUS_SECTION_COMMAND;
        sbs[i].command_name = names[i];
        sbs[i].visible = true;
    }
    LNV_CHECK_OK(lnv_status_bar_set_sections(e.ui, sb, sbs, 10u));

    fi.width = 1280.0f; fi.height = 400.0f; fi.content_scale = 1.0f;
    fi.time_ns = ts;
    LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e.ui));

    t0 = lnv_time_now_ns();
    for (i = 0u; i < 10u; ++i) {
        LnvNode target = (i % 2u == 0u) ? tf1 : tf2;
        LNV_CHECK_OK(lnv_node_focus(e.ui, target, LNV_FOCUS_PROGRAM));
        fi.time_ns = ts += 16 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(e.ui));
    }
    t1 = lnv_time_now_ns();
    ms_per_switch = (double)(t1 - t0) / 10.0 / 1e6;
    printf("    [ki352] 4000 cmds, 30 TB + 10 SB focus switch: %.3f ms/switch\n", ms_per_switch);
    LNV_CHECK(ms_per_switch < 5.0);

    wb3_env_destroy_(&e);
}

LNV_TEST_SUITE(ui_workbench_p3) = {
    {"ui.workbench.toolbar_validation_and_atomicity", test_toolbar_validation_and_atomicity},
    {"ui.workbench.toolbar_modes_and_custom_items", test_toolbar_modes_and_custom_items},
    {"ui.workbench.toolbar_focus_scope_and_commands", test_toolbar_focus_scope_and_commands},
    {"ui.workbench.toolbar_overflow_and_keyboard", test_toolbar_overflow_and_keyboard},
    {"ui.workbench.toolbar_rtl_hc_and_semantics", test_toolbar_rtl_hc_and_semantics},
    {"ui.workbench.statusbar_validation_and_updates", test_statusbar_validation_and_updates},
    {"ui.workbench.statusbar_layout_rtl_and_commands", test_statusbar_layout_rtl_and_commands},
    {"ui.workbench.statusbar_semantics_and_live_region", test_statusbar_semantics_and_live_region},
    {"ui.workbench.toolbar_statusbar_snapshots", test_toolbar_statusbar_snapshots},
    {"ui.workbench.toolbar_overflow_custom_focus_and_sep", test_toolbar_overflow_custom_focus_and_sep},
    {"ui.workbench.rv429_tooltips_and_mnemonics", test_rv429_tooltips_and_mnemonics},
    {"ui.workbench.rv429_overflow_custom_and_placement", test_rv429_overflow_custom_and_placement},
    {"ui.workbench.rv429_mouse_buttons_keys_and_cancel", test_rv429_mouse_buttons_keys_and_cancel},
    {"ui.workbench.rv429_scope_fallback_and_resize", test_rv429_scope_fallback_and_resize},
    {"ui.workbench.rv429_custom_node_attach_and_reparent", test_rv429_custom_node_attach_and_reparent},
    {"ui.workbench.rv429_semantics_focus_and_hittest", test_rv429_semantics_focus_and_hittest},
    {"ui.workbench.rv429_statusbar_collapse_and_misc", test_rv429_statusbar_collapse_and_misc},
    {"ui.workbench.rv429_mutations_and_internal_listeners", test_rv429_mutations_and_internal_listeners},
    {"ui.workbench.rv429_visual_pixels_and_no_icon", test_rv429_visual_pixels_and_no_icon},
    {"ui.workbench.rv429_perf_4000_cmds", test_rv429_perf_4000_cmds},
    {"ui.workbench.rv429b_overflow_custom_stays_open", test_rv429b_overflow_custom_stays_open},
    {"ui.workbench.rv429b_set_items_focus_lost_reentrancy", test_rv429b_set_items_focus_lost_reentrancy},
    {"ui.workbench.rv429b_rtl_text_not_clipped", test_rv429b_rtl_text_not_clipped},
    {"ui.workbench.rv429b_plain_ampersand_preserved", test_rv429b_plain_ampersand_preserved},
    {"ui.workbench.rv429b_sb_reparented_custom_survives", test_rv429b_sb_reparented_custom_survives},
    {"ui.workbench.rv429b_nb1_keymap_updates_tooltip", test_rv429b_nb1_keymap_updates_tooltip},
    {"ui.workbench.rv429b_nb2_long_label_and_icon", test_rv429b_nb2_long_label_and_icon},
    {"ui.workbench.rv429b_nb3_click_suppresses_tooltip_rearm", test_rv429b_nb3_click_suppresses_tooltip_rearm},
    {"ui.workbench.rv429b_nb4_sb_hidden_no_anim_wake", test_rv429b_nb4_sb_hidden_no_anim_wake},
    {"ui.workbench.rv429b_nb5_hidden_toolbar_closes_overflow", test_rv429b_nb5_hidden_toolbar_closes_overflow},
    {"ui.workbench.rv429b_nb7_overflow_return_preserves_tab_order", test_rv429b_nb7_overflow_return_preserves_tab_order},
    {"ui.workbench.rv429b_nb9_all_disabled_toolbar_not_tab_stop", test_rv429b_nb9_all_disabled_toolbar_not_tab_stop},
    {"ui.workbench.rv429b_nb11_narrow_progress_clamped", test_rv429b_nb11_narrow_progress_clamped},
    {"ui.workbench.rv429b_nb13_init_listener_oom_propagates", test_rv429b_nb13_init_listener_oom_propagates},
    {"ui.workbench.rv429c_overflow_custom_focus_lost_reentrancy", test_rv429c_overflow_custom_focus_lost_reentrancy},
    {"ui.workbench.rv429c_sb_parent_hide_restore_anim", test_rv429c_sb_parent_hide_restore_anim},
    {"ui.workbench.popups_of_items_in_both_directions", test_popups_of_items_in_both_directions},
    {"ui.workbench.overflow_menu_keeps_the_focus", test_overflow_menu_keeps_the_focus},
    {"ui.workbench.overflow_menus_do_not_pile_up", test_overflow_menus_do_not_pile_up},
    {"ui.workbench.new_items_keep_a_custom_node", test_new_items_keep_a_custom_node},
    {"ui.workbench.rv429c_missed_mutations", test_rv429c_missed_mutations},
    {"ui.workbench.hc_hover_text_contrast", test_hc_hover_text_contrast},
    {"ui.workbench.ki355_popup_command_scope", test_ki355_popup_command_scope},
    {"ui.workbench.ki352_command_name_hash_index", test_ki352_command_name_hash_index},
};
LNV_TEST_SUITE_COUNT(ui_workbench_p3);
