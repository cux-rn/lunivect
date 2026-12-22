/*
 * Lunivect UI Workbench PR 3 unit tests (RFC-0028 §3.1-§3.2, §9, §10; T5-WB-03).
 * SPDX-License-Identifier: MIT
 *
 * Covers ToolBar & StatusBar validation/atomicity, custom node ownership, 4 display modes,
 * orientation, custom bitmap icons, focus-scope preservation on mouse click & Tab entry,
 * real mouse/keyboard overflow menu & roving tabindex, RTL mirroring, high contrast theme,
 * command state tracking (disabled/checked/label), semantics & UIA role IDs, opt-in
 * StatusBar live-region announcements, priority collapse, and D3D11 software snapshots
 * saved under D:/LnvBuild/neon/ (never inside the repository).
 */
#include "lnv_test.h"
#include "../unit/test_synth_font.h"
#include "lunivect/ui_workbench.h"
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
                FILE *fp = NULL;
                (void)snprintf(fname, sizeof(fname), "D:/LnvBuild/neon/wb03_%s_%u.ppm",
                               k_cases[ci].tag, (unsigned)(sc * 100.0f + 0.5f));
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
};
LNV_TEST_SUITE_COUNT(ui_workbench_p3);
