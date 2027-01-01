/*
 * Lunivect UI tests - Document Tabs (T5-WB-06, RFC-0028 §8.1-8.4):
 * pinned tabs, dirty indicators, DockSpace JSON "pinned", shared MRU Ctrl+Tab switcher,
 * RTL, overflow scroll/shrink, high contrast, two-way bindings, randomized oracle, and OOM sweep.
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"
#include "ui_derived.h"
#include "../unit/test_synth_font.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_workbench.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lnv_test.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Shared Test Fixture & Helpers ========================================================== */

typedef struct DtFx_ {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvUi *ui;
    LnvTheme *theme;
    int64_t now_ns;
    char last_announce[512];
    uint32_t announce_count;
    uint32_t name_changed_count;
    LnvSemanticId last_name_changed_id;
} DtFx_;

static void dt_sem_obs_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    DtFx_ *f = (DtFx_ *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_LIVE_REGION && events[i].announcement != NULL) {
            snprintf(f->last_announce, sizeof(f->last_announce), "%s", events[i].announcement);
            f->announce_count++;
        } else if (events[i].kind == LNV_SEM_EVENT_NAME_CHANGED) {
            f->name_changed_count++;
            f->last_name_changed_id = events[i].id;
        }
    }
}

static bool dt_fx_init_host_(DtFx_ *f, LnvBuiltinTheme theme_id, bool with_drag, const LnvUiHostServices *host)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(f, 0, sizeof(*f));
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    cd.allocator = &f->tracker.iface;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    if (lnv_theme_create_builtin(f->ctx, theme_id, NULL, &f->theme) != LNV_OK) return false;
    ud.theme = f->theme;
    ud.host = host;
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) return false;
    if (lnv_ui_register_builtin_widgets(
            f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) != LNV_OK) {
        return false;
    }
    if (with_drag) {
        if (lnv_ui_enable_drag_drop(f->ui, NULL) != LNV_OK) return false;
    }
    (void)lnv_ui_set_semantic_observer(f->ui, dt_sem_obs_, f);
    f->now_ns = 16 * LNV_NS_PER_MS;
    return true;
}

static bool dt_fx_init_ex_(DtFx_ *f, LnvBuiltinTheme theme_id, bool with_drag)
{
    return dt_fx_init_host_(f, theme_id, with_drag, NULL);
}

static void dt_fx_fini_(DtFx_ *f)
{
    LnvAllocStats st;
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    if (f->theme != NULL) lnv_theme_release(f->theme);
    if (f->ctx != NULL) {
        LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
        lnv_context_destroy(f->ctx);
    }
    lnv_tracking_allocator_stats(&f->tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->tracker);
    f->ui = NULL;
    f->theme = NULL;
    f->ctx = NULL;
}

static void dt_step_(DtFx_ *f, float w, float h, int64_t advance_ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now_ns += advance_ms * LNV_NS_PER_MS;
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void dt_key_(DtFx_ *f, LnvEventType type, LnvKey key, uint32_t sc, uint32_t mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now_ns;
    ev.u.key.key = key;
    ev.u.key.scancode = sc;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
}

static void dt_key_down_(DtFx_ *f, LnvKey key, uint32_t mods)
{
    dt_key_(f, LNV_EVENT_KEY_DOWN, key, 0u, mods);
}

static void dt_ctrl_up_(DtFx_ *f)
{
    dt_key_(f, LNV_EVENT_KEY_UP, LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LCTRL), LNV_SCANCODE_LCTRL, 0u);
}

static void dt_ptr_(DtFx_ *f, LnvEventType type, float x, float y, uint32_t btn,
                    uint32_t ptype, float wheel_y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now_ns;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.pointer_type = ptype;
    ev.u.pointer.button = btn;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.wheel_y = wheel_y;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
}

static bool dt_tab_rect_(const LnvUi *ui, LnvNode tv, uint32_t idx, LnvRect *out_tab, LnvRect *out_close)
{
    bool ok = lnv_wtab_drawn_rect_for_test_(ui, tv, idx, out_tab);
    if (out_close != NULL) (void)lnv_wtab_tab_rects_for_test_(ui, tv, idx, NULL, out_close);
    return ok;
}

static LnvNode dt_add_tab_(LnvUi *ui, LnvNode tv, const char *title, bool closable, bool pinned, bool dirty)
{
    LnvNode p = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &p));
    LNV_CHECK_OK(lnv_node_set_string(ui, p, LNV_PROP_TAB_VIEW_TITLE, title));
    LNV_CHECK_OK(lnv_node_set_bool(ui, p, LNV_PROP_TAB_VIEW_CLOSABLE, closable));
    if (pinned) LNV_CHECK_OK(lnv_node_set_bool(ui, p, LNV_PROP_TAB_VIEW_PINNED, true));
    if (dirty) LNV_CHECK_OK(lnv_node_set_bool(ui, p, LNV_PROP_TAB_VIEW_DIRTY, true));
    LNV_CHECK_OK(lnv_node_append(ui, tv, p));
    return p;
}

typedef struct DtTabRec_ {
    uint32_t change_count;
    int32_t last_old;
    int32_t last_new;
    uint32_t close_count;
    int32_t last_close_idx;
    LnvNode last_close_page;
    uint32_t parent_keys;
    LnvKey last_parent_key;
    char last_dock_close[64];
    uint32_t dock_close_count;
    /* Optional re-entrancy hook on tab change / active panel change. */
    int reenter_mode; /* 1=switch to reenter_target_idx, 2=destroy reenter_node */
    int32_t reenter_target_idx;
    LnvNode reenter_node;
} DtTabRec_;

static void dt_on_tab_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DtTabRec_ *r = (DtTabRec_ *)user;
    const LnvTabChangeEventArgs *a = (const LnvTabChangeEventArgs *)ev->args;
    r->change_count++;
    if (a != NULL) {
        r->last_old = a->old_index;
        r->last_new = a->new_index;
    }
    if (r->reenter_mode == 1) {
        r->reenter_mode = 0;
        (void)lnv_node_set_int(ui, r->reenter_node, LNV_PROP_SELECTED_INDEX, r->reenter_target_idx);
    } else if (r->reenter_mode == 2) {
        LnvNode dead = r->reenter_node;
        r->reenter_mode = 0;
        r->reenter_node.id = 0u;
        (void)lnv_node_destroy(ui, dead);
    }
}

static void dt_on_tab_close_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DtTabRec_ *r = (DtTabRec_ *)user;
    const LnvTabCloseEventArgs *a = (const LnvTabCloseEventArgs *)ev->args;
    LNV_UNUSED(ui);
    r->close_count++;
    if (a != NULL) {
        r->last_close_idx = a->index;
        r->last_close_page = a->page;
    }
}

static void dt_on_dock_close_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DtTabRec_ *r = (DtTabRec_ *)user;
    const LnvDockEventArgs *a = (const LnvDockEventArgs *)ev->args;
    LNV_UNUSED(ui);
    r->dock_close_count++;
    if (a != NULL && a->panel_id != NULL) {
        snprintf(r->last_dock_close, sizeof(r->last_dock_close), "%s", a->panel_id);
    }
}

static void dt_on_parent_key_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DtTabRec_ *r = (DtTabRec_ *)user;
    LNV_UNUSED(ui);
    if (ev->input != NULL && ev->input->type == LNV_EVENT_KEY_DOWN) {
        r->parent_keys++;
        r->last_parent_key = ev->input->u.key.key;
    }
}

/* ==== 1. TabView Pinned Order & Close Suppression ============================================ */

static void test_doc_tabs_tab_view_pinned_order_and_close_suppression(void)
{
    DtFx_ f;
    LnvNode box = {0u}, tv = {0u}, p[4];
    DtTabRec_ rec;
    LnvRect r[4], c[4];
    int32_t sel = -1;
    uint32_t i;

    LNV_REQUIRE(dt_fx_init_ex_(&f, LNV_BUILTIN_THEME_LIGHT, false));
    memset(&rec, 0, sizeof(rec));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), box));
    LNV_CHECK_OK(lnv_node_on(f.ui, box, LNV_UI_EVENT_KEY_DOWN, 0u, dt_on_parent_key_, &rec, NULL));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(420.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, box, tv));
    LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_TAB_CHANGE, 0u, dt_on_tab_change_, &rec, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_TAB_CLOSE_REQUESTED, 0u, dt_on_tab_close_, &rec, NULL));

    /* Child order: [0:Alpha, 1:Beta(pinned), 2:Gamma, 3:Delta(pinned)].
     * Visual order MUST be: [1:Beta, 3:Delta, 0:Alpha, 2:Gamma] while child indices stay 0,1,2,3. */
    p[0] = dt_add_tab_(f.ui, tv, "Alpha", true, false, false);
    p[1] = dt_add_tab_(f.ui, tv, "Beta", true, true, false);
    p[2] = dt_add_tab_(f.ui, tv, "Gamma", true, false, false);
    p[3] = dt_add_tab_(f.ui, tv, "Delta", true, true, false);
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tv, LNV_PROP_SELECTED_INDEX, 0));
    dt_step_(&f, 480.0f, 240.0f, 16);

    /* Child order unchanged. */
    LNV_CHECK(lnv_node_first_child(f.ui, tv).id == p[0].id);
    for (i = 0u; i < 4u; ++i) {
        LNV_CHECK(dt_tab_rect_(f.ui, tv, i, &r[i], &c[i]));
    }
    /* LTR visual positions: r[1].x < r[3].x < r[0].x < r[2].x. */
    LNV_CHECK(r[1].x < r[3].x);
    LNV_CHECK(r[3].x < r[0].x);
    LNV_CHECK(r[0].x < r[2].x);
    /* Pinned tabs have no close button rect; unpinned closable tabs do. */
    LNV_CHECK(c[1].w == 0.0f && c[3].w == 0.0f);
    LNV_CHECK(c[0].w > 0.0f && c[2].w > 0.0f);

    /* Keyboard navigation follows visual order: Home->1, Right->3, Right->0, Right->2, End->2, Left->0. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
    dt_step_(&f, 480.0f, 240.0f, 16);
    rec.change_count = 0u;
    dt_key_down_(&f, LNV_KEY_HOME, 0u);
    dt_step_(&f, 480.0f, 240.0f, 16);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tv, LNV_PROP_SELECTED_INDEX), 1);
    LNV_CHECK_EQ_INT((int)rec.change_count, 1);
    LNV_CHECK_EQ_INT(rec.last_old, 0);
    LNV_CHECK_EQ_INT(rec.last_new, 1);

    dt_key_down_(&f, LNV_KEY_RIGHT, 0u);
    dt_step_(&f, 480.0f, 240.0f, 16);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tv, LNV_PROP_SELECTED_INDEX), 3);

    /* Linear Ctrl+Tab also follows visual order (3 -> 0 -> 2 -> 1). */
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 480.0f, 240.0f, 16);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tv, LNV_PROP_SELECTED_INDEX), 0);

    dt_key_down_(&f, LNV_KEY_END, 0u);
    dt_step_(&f, 480.0f, 240.0f, 16);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tv, LNV_PROP_SELECTED_INDEX), 2);
    (void)sel;

    /* Close suppression on pinned tab (page 1): middle-click, Ctrl+W, Delete do NOT close and do NOT eat keys. */
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tv, LNV_PROP_SELECTED_INDEX, 1));
    dt_step_(&f, 480.0f, 240.0f, 16);
    rec.close_count = 0u;
    rec.parent_keys = 0u;
    dt_ptr_(&f, LNV_EVENT_POINTER_DOWN, r[1].x + r[1].w * 0.5f, r[1].y + r[1].h * 0.5f,
            LNV_BUTTON_MIDDLE, LNV_POINTER_MOUSE, 0.0f);
    dt_ptr_(&f, LNV_EVENT_POINTER_UP, r[1].x + r[1].w * 0.5f, r[1].y + r[1].h * 0.5f,
            LNV_BUTTON_MIDDLE, LNV_POINTER_MOUSE, 0.0f);
    dt_key_down_(&f, (LnvKey)'w', LNV_MOD_CTRL);
    dt_key_down_(&f, LNV_KEY_DELETE, 0u);
    dt_step_(&f, 480.0f, 240.0f, 16);
    LNV_CHECK_EQ_INT((int)rec.close_count, 0);
    LNV_CHECK_EQ_INT((int)rec.parent_keys, 2); /* neither Ctrl+W nor Delete eaten */

    /* Unpinned closable tab (page 0): Ctrl+W and middle-click request close cleanly. */
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tv, LNV_PROP_SELECTED_INDEX, 0));
    dt_step_(&f, 480.0f, 240.0f, 16);
    rec.parent_keys = 0u;
    dt_key_down_(&f, (LnvKey)'w', LNV_MOD_CTRL);
    dt_step_(&f, 480.0f, 240.0f, 16);
    LNV_CHECK_EQ_INT((int)rec.close_count, 1);
    LNV_CHECK_EQ_INT(rec.last_close_idx, 0);
    LNV_CHECK(rec.last_close_page.id == p[0].id);
    LNV_CHECK_EQ_INT((int)rec.parent_keys, 0);

    /* RTL flips visual order: pinned tabs cluster on the RIGHT (r[1].x > r[3].x > r[0].x > r[2].x). */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_DIRECTION, 2u));
    dt_step_(&f, 480.0f, 240.0f, 16);
    for (i = 0u; i < 4u; ++i) {
        LNV_CHECK(dt_tab_rect_(f.ui, tv, i, &r[i], &c[i]));
    }
    LNV_CHECK(r[1].x > r[3].x);
    LNV_CHECK(r[3].x > r[0].x);
    LNV_CHECK(r[0].x > r[2].x);

    /* Programmatic destroy of pinned page still succeeds cleanly. */
    lnv_node_destroy(f.ui, p[1]);
    dt_step_(&f, 480.0f, 240.0f, 16);
    LNV_CHECK_EQ_INT((int)lnv_node_child_count(f.ui, tv), 3);

    dt_fx_fini_(&f);
}

/* ==== 2. TabView Reorder Stays Within Pinned / Unpinned Groups =============================== */

typedef struct DtDropCtx_ {
    LnvNode tv;
    uint32_t drops;
    uint32_t last_index;
    LnvNode dragged;
} DtDropCtx_;

static void dt_on_drop_move_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DtDropCtx_ *dc = (DtDropCtx_ *)user;
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
    LnvNode before = {0u};
    LnvNode ch;
    uint32_t i = 0u;
    if (a == NULL) return;
    dc->drops++;
    dc->last_index = a->place.index;
    for (ch = lnv_node_first_child(ui, dc->tv); ch.id != 0u; ch = lnv_node_next_sibling(ui, ch), ++i) {
        if (i == a->place.index) {
            before = ch;
            break;
        }
    }
    if (dc->dragged.id != 0u) {
        (void)ui->kind.tab_view->move_page(ui, dc->tv, dc->dragged, before);
    }
}

static void dt_on_drag_over_move_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ev);
    LNV_UNUSED(user);
    (void)lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_MOVE, NULL);
}

static void test_doc_tabs_tab_view_pinned_reorder_groups(void)
{
    DtFx_ f;
    LnvNode tv = {0u}, p[4];
    DtDropCtx_ dc;
    LnvRect r[4], c[4];
    uint32_t i;

    LNV_REQUIRE(dt_fx_init_ex_(&f, LNV_BUILTIN_THEME_LIGHT, true));
    memset(&dc, 0, sizeof(dc));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, tv, LNV_PROP_CAN_REORDER, true));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), tv));
    dc.tv = tv;
    LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_DRAG_OVER, 0u, dt_on_drag_over_move_, &dc, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_DROP, 0u, dt_on_drop_move_, &dc, NULL));

    /* Child order: [0:U0, 1:P0(pinned), 2:U1, 3:P1(pinned)].
     * Visual order: [P0(1), P1(3) | U0(0), U1(2)]. */
    p[0] = dt_add_tab_(f.ui, tv, "U0", false, false, false);
    p[1] = dt_add_tab_(f.ui, tv, "P0", false, true, false);
    p[2] = dt_add_tab_(f.ui, tv, "U1", false, false, false);
    p[3] = dt_add_tab_(f.ui, tv, "P1", false, true, false);
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tv, LNV_PROP_SELECTED_INDEX, 3));
    dt_step_(&f, 440.0f, 220.0f, 16);

    /* Alt+Right / lnv_ui_move_selected on P1 (last pinned) must NOT cross into unpinned group! */
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
    dt_step_(&f, 440.0f, 220.0f, 16);
    dc.drops = 0u;
    dc.dragged = p[3];
    dt_key_down_(&f, LNV_KEY_RIGHT, LNV_MOD_ALT);
    dt_step_(&f, 440.0f, 220.0f, 16);
    LNV_CHECK_EQ_INT((int)dc.drops, 0);
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, tv, +1));
    dt_step_(&f, 440.0f, 220.0f, 16);
    LNV_CHECK_EQ_INT((int)dc.drops, 0);

    /* Alt+Left on P1 DOES swap it before P0 (child index 1). */
    dt_key_down_(&f, LNV_KEY_LEFT, LNV_MOD_ALT);
    dt_step_(&f, 440.0f, 220.0f, 16);
    LNV_CHECK_EQ_INT((int)dc.drops, 1);
    LNV_CHECK_EQ_INT((int)dc.last_index, 1);
    /* Visual order is now [P1, P0 | U0, U1]. */
    for (i = 0u; i < 4u; ++i) LNV_CHECK(dt_tab_rect_(f.ui, tv, i, &r[i], &c[i]));
    /* After moving P1 before P0, child 1 is P1 and child 2 is P0 -> r[1].x < r[2].x. */
    LNV_CHECK(r[1].x < r[2].x);

    /* Drag P1 all the way past U1 to the far right: clamped to end of pinned group (after P0). */
    dc.drops = 0u;
    dc.dragged = p[3]; /* currently child 1 */
    dt_ptr_(&f, LNV_EVENT_POINTER_DOWN, r[1].x + r[1].w * 0.5f, r[1].y + r[1].h * 0.5f,
            LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0.0f);
    dt_step_(&f, 440.0f, 220.0f, 16);
    dt_ptr_(&f, LNV_EVENT_POINTER_MOVE, 390.0f, r[1].y + r[1].h * 0.5f,
            LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0.0f);
    dt_step_(&f, 440.0f, 220.0f, 16);
    dt_ptr_(&f, LNV_EVENT_POINTER_UP, 390.0f, r[1].y + r[1].h * 0.5f,
            LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0.0f);
    dt_step_(&f, 440.0f, 220.0f, 16);
    LNV_CHECK_EQ_INT((int)dc.drops, 1);
    /* Both pinned tabs remain strictly left of unpinned tabs (visual order [P0, P1 | U0, U1]). */
    {
        const LnvUiNode_ *tvn = lnv_ui_get_node_(f.ui, tv);
        LNV_CHECK_EQ_INT((int)lnv_w_tab_view_pinned_count_(f.ui, tvn), 2);
        LNV_CHECK(lnv_w_tab_view_page_to_visual_(f.ui, tvn, 0u) >= 2u); /* U0 stays in unpinned group */
    }

    /* Alt+Left on U0 (first unpinned) must NOT cross into pinned group! */
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tv, LNV_PROP_SELECTED_INDEX, 0));
    dt_step_(&f, 440.0f, 220.0f, 16);
    dc.drops = 0u;
    dc.dragged = p[0];
    dt_key_down_(&f, LNV_KEY_LEFT, LNV_MOD_ALT);
    dt_step_(&f, 440.0f, 220.0f, 16);
    LNV_CHECK_EQ_INT((int)dc.drops, 0);

    dt_fx_fini_(&f);
}

/* ==== 3. TabView Dirty Layout Width, Touch Close, A11y Strings, HC, RTL & Overflow =========== */

static void test_doc_tabs_tab_view_dirty_layout_hover_a11y_and_hc(void)
{
    DtFx_ f;
    LnvNode tv = {0u}, p_pin = {0u}, p_uncl = {0u}, p_clos = {0u};
    LnvRect r_clean, c_clean, r_dirty, c_dirty, r_clos, c_clos;
    LnvSemanticId kids[8];
    LnvSemanticInfo info;
    DtTabRec_ rec;
    uint32_t kcnt;

    LNV_REQUIRE(dt_fx_init_ex_(&f, LNV_BUILTIN_THEME_HIGH_CONTRAST, false));
    memset(&rec, 0, sizeof(rec));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(380.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), tv));
    LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_TAB_CLOSE_REQUESTED, 0u, dt_on_tab_close_, &rec, NULL));

    p_uncl = dt_add_tab_(f.ui, tv, "Notes", false, false, false);
    p_pin = dt_add_tab_(f.ui, tv, "Pinned", true, true, false);
    p_clos = dt_add_tab_(f.ui, tv, "Edit", true, false, true);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, p_pin, LNV_PROP_ACCESSIBLE_DESCRIPTION, "workspace"));
    dt_step_(&f, 420.0f, 220.0f, 16);

    /* Unclosable tab widens when dirty=true (inline dot reserves layout width). */
    LNV_CHECK(dt_tab_rect_(f.ui, tv, 0u, &r_clean, &c_clean));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, p_uncl, LNV_PROP_TAB_VIEW_DIRTY, true));
    dt_step_(&f, 420.0f, 220.0f, 16);
    LNV_CHECK(dt_tab_rect_(f.ui, tv, 0u, &r_dirty, &c_dirty));
    LNV_CHECK(r_dirty.w > r_clean.w + 4.0f);

    /* Pinned tab also widens when dirty=true (inline dot next to title + pin at trail). */
    LNV_CHECK(dt_tab_rect_(f.ui, tv, 1u, &r_clean, &c_clean));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, p_pin, LNV_PROP_TAB_VIEW_DIRTY, true));
    dt_step_(&f, 420.0f, 220.0f, 16);
    LNV_CHECK(dt_tab_rect_(f.ui, tv, 1u, &r_dirty, &c_dirty));
    LNV_CHECK(r_dirty.w > r_clean.w + 4.0f);

    /* Touch tap directly on closable dirty tab's dot/close slot requests close (no hover on touch). */
    LNV_CHECK(dt_tab_rect_(f.ui, tv, 2u, &r_clos, &c_clos));
    LNV_CHECK(c_clos.w > 0.0f);
    dt_ptr_(&f, LNV_EVENT_POINTER_DOWN, c_clos.x + c_clos.w * 0.5f, c_clos.y + c_clos.h * 0.5f,
            LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 0.0f);
    dt_ptr_(&f, LNV_EVENT_POINTER_UP, c_clos.x + c_clos.w * 0.5f, c_clos.y + c_clos.h * 0.5f,
            LNV_BUTTON_LEFT, LNV_POINTER_TOUCH, 0.0f);
    dt_step_(&f, 420.0f, 220.0f, 16);
    LNV_CHECK_EQ_INT((int)rec.close_count, 1);
    LNV_CHECK_EQ_INT(rec.last_close_idx, 2);
    LNV_CHECK(rec.last_close_page.id == p_clos.id);

    /* Semantic children follow visual order: [p_pin (sub_id=2), p_uncl (1), p_clos (3)], pos_in_set 1..3. */
    kcnt = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(tv), kids, 8u);
    LNV_REQUIRE(kcnt >= 3u);
    LNV_CHECK_EQ_INT((int)kids[0].sub_id, 2); /* page 1 (pinned) first */
    memset(&info, 0, sizeof(info));
    info.size = (uint32_t)sizeof(info);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, kids[0], &info));
    LNV_CHECK_EQ_INT((int)info.pos_in_set, 1);
    LNV_CHECK_EQ_INT((int)info.set_size, 3);
    LNV_REQUIRE(info.base.description != NULL);
    LNV_CHECK(strstr(info.base.description, "pinned") != NULL);
    LNV_CHECK(strstr(info.base.description, "modified") != NULL);
    LNV_CHECK(strstr(info.base.description, "workspace") != NULL);

    /* Built-in string overrides replace "pinned" and "modified". */
    {
        static const LnvUiStringEntry ov[2] = {
            {LNV_UI_STR_TAB_MODIFIED, "unsaved"},
            {LNV_UI_STR_TAB_PINNED, "locked"},
        };
        LNV_CHECK_OK(lnv_ui_set_string_overrides(f.ui, ov, 2u));
        dt_step_(&f, 420.0f, 220.0f, 16);
        memset(&info, 0, sizeof(info));
        info.size = (uint32_t)sizeof(info);
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, kids[0], &info));
        LNV_REQUIRE(info.base.description != NULL);
        LNV_CHECK(strstr(info.base.description, "locked") != NULL);
        LNV_CHECK(strstr(info.base.description, "unsaved") != NULL);
        LNV_CHECK(strstr(info.base.description, "workspace") != NULL);
    }

    /* Overflow modes (SCROLL and SHRINK) + narrow width do not crash and keep pinned first. */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_TAB_OVERFLOW, 0u)); /* SCROLL */
    dt_step_(&f, 420.0f, 220.0f, 16);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_TAB_OVERFLOW, 1u)); /* SHRINK */
    dt_step_(&f, 420.0f, 220.0f, 16);
    LNV_CHECK(dt_tab_rect_(f.ui, tv, 1u, &r_dirty, &c_dirty));
    LNV_CHECK(dt_tab_rect_(f.ui, tv, 0u, &r_clean, &c_clean));
    LNV_CHECK(r_dirty.x < r_clean.x);
    LNV_CHECK(r_dirty.w > 0.0f && r_clean.w > 0.0f);

    dt_fx_fini_(&f);
}

/* ==== 4. DockSpace Pinned, Dirty, Older-Size Compat & JSON Persistence ======================= */

static void test_doc_tabs_dock_space_pinned_dirty_compat_and_json(void)
{
    DtFx_ f;
    LnvNode box = {0u}, dock = {0u}, c1 = {0u}, c2 = {0u}, c3 = {0u};
    LnvDockPanelDesc pd;
    DtTabRec_ rec;
    bool pinned = false, dirty = false;
    LnvStrBuf js;
    LnvSemanticId kids[16];
    uint32_t kcnt, i;
    bool saw_p2_desc = false, saw_p2_close_btn = false;

    LNV_REQUIRE(dt_fx_init_ex_(&f, LNV_BUILTIN_THEME_LIGHT, false));
    memset(&rec, 0, sizeof(rec));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), box));
    LNV_CHECK_OK(lnv_node_on(f.ui, box, LNV_UI_EVENT_KEY_DOWN, 0u, dt_on_parent_key_, &rec, NULL));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(480.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(260.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, box, dock));
    LNV_CHECK_OK(lnv_node_on(f.ui, dock, LNV_UI_EVENT_PANEL_CLOSE, 0u, dt_on_dock_close_, &rec, NULL));

    /* Backward compatibility: caller using pre-v2 LnvDockPanelDesc size before `pinned`/`dirty`. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c1) == LNV_OK);
    pd = lnv_dock_panel_desc_default();
    pd.size = (uint32_t)offsetof(LnvDockPanelDesc, pinned);
    pd.panel_id = "p1";
    pd.title_utf8 = "One";
    pd.content = c1;
    pd.pinned = true; /* MUST be ignored because caller's struct size ends before `pinned` */
    pd.dirty = true;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    LNV_CHECK_OK(lnv_dock_space_is_panel_pinned(f.ui, dock, "p1", &pinned));
    LNV_CHECK_OK(lnv_dock_space_is_panel_dirty(f.ui, dock, "p1", &dirty));
    LNV_CHECK(!pinned && !dirty);

    /* Full size with pinned=true, dirty=true. */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c2) == LNV_OK);
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "p2";
    pd.title_utf8 = "Two";
    pd.content = c2;
    pd.pinned = true;
    pd.dirty = true;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &pd, "p1", LNV_DOCK_DROP_CENTER, 0.5f));
    LNV_CHECK_OK(lnv_dock_space_is_panel_pinned(f.ui, dock, "p2", &pinned));
    LNV_CHECK_OK(lnv_dock_space_is_panel_dirty(f.ui, dock, "p2", &dirty));
    LNV_CHECK(pinned && dirty);

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &c3) == LNV_OK);
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "p3";
    pd.title_utf8 = "Three";
    pd.content = c3;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &pd, "p1", LNV_DOCK_DROP_RIGHT, 0.4f));
    LNV_CHECK_OK(lnv_dock_space_set_panel_dirty(f.ui, dock, "p3", true));
    LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "p2"));
    dt_step_(&f, 520.0f, 300.0f, 16);

    /* Close suppression on pinned "p2": Ctrl+W / Delete neither emit onPanelClose nor eat keys. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, dock, LNV_FOCUS_PROGRAM));
    dt_step_(&f, 520.0f, 300.0f, 16);
    rec.parent_keys = 0u;
    rec.dock_close_count = 0u;
    dt_key_down_(&f, (LnvKey)'w', LNV_MOD_CTRL);
    dt_key_down_(&f, LNV_KEY_DELETE, 0u);
    dt_step_(&f, 520.0f, 300.0f, 16);
    LNV_CHECK_EQ_INT((int)rec.dock_close_count, 0);
    LNV_CHECK_EQ_INT((int)rec.parent_keys, 2);

    /* Semantics: pinned "p2" appears at pos_in_set=1 before "p1", has description "pinned, modified",
     * and exposes NO virtual Close button. */
    kcnt = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(dock), kids, 16u);
    for (i = 0u; i < kcnt; ++i) {
        LnvSemanticInfo info;
        memset(&info, 0, sizeof(info));
        info.size = (uint32_t)sizeof(info);
        if (lnv_ui_semantic_info(f.ui, kids[i], &info) == LNV_OK) {
            if (info.base.role == LNV_ROLE_TAB && info.base.name != NULL && strcmp(info.base.name, "Two") == 0) {
                LNV_CHECK_EQ_INT((int)info.pos_in_set, 1);
                LNV_REQUIRE(info.base.description != NULL);
                LNV_CHECK(strstr(info.base.description, "pinned") != NULL);
                LNV_CHECK(strstr(info.base.description, "modified") != NULL);
                saw_p2_desc = true;
            }
            if (info.base.role == LNV_ROLE_BUTTON && info.controls.node.id == c2.id) {
                saw_p2_close_btn = true;
            }
        }
    }
    LNV_CHECK(saw_p2_desc && !saw_p2_close_btn);

    /* JSON save_layout: saves "pinned":["p2"], keeps "panels":["p1","p2"] in index order, omits "dirty". */
    lnv_strbuf_init(&js, lnv_default_allocator());
    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &js));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "\"panels\":[\"p1\",\"p2\"]") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "\"pinned\":[\"p2\"]") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "dirty") == NULL);

    /* Unpin p2, reload saved JSON -> p2 becomes pinned again; dirty untouched. */
    LNV_CHECK_OK(lnv_dock_space_set_panel_pinned(f.ui, dock, "p2", false));
    LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, lnv_strbuf_cstr(&js), js.len));
    LNV_CHECK_OK(lnv_dock_space_is_panel_pinned(f.ui, dock, "p2", &pinned));
    LNV_CHECK_OK(lnv_dock_space_is_panel_dirty(f.ui, dock, "p2", &dirty));
    LNV_CHECK(pinned && dirty);

    /* Cross-group or unknown ID in "pinned" is ignored cleanly; duplicate or non-array rejected atomically. */
    {
        static const char k_cross[] =
            "{\"version\":1,\"active\":\"p1\",\"root\":{\"type\":\"split\",\"vertical\":false,\"ratio\":0.5,"
            "\"first\":{\"type\":\"tabs\",\"panels\":[\"p1\",\"p2\"],\"active\":0,\"pinned\":[\"p3\",\"ghost\",\"p1\"]},"
            "\"second\":{\"type\":\"tabs\",\"panels\":[\"p3\"],\"active\":0}}}";
        static const char k_dup[] =
            "{\"version\":1,\"active\":\"p1\",\"root\":{\"type\":\"tabs\",\"panels\":[\"p1\",\"p2\",\"p3\"],"
            "\"active\":0,\"pinned\":[\"p1\",\"p1\"]}}";
        static const char k_old[] =
            "{\"version\":1,\"active\":\"p1\",\"root\":{\"type\":\"tabs\",\"panels\":[\"p1\",\"p2\",\"p3\"],"
            "\"active\":0}}";

        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, k_cross, strlen(k_cross)));
        LNV_CHECK_OK(lnv_dock_space_is_panel_pinned(f.ui, dock, "p1", &pinned));
        LNV_CHECK(pinned);
        LNV_CHECK_OK(lnv_dock_space_is_panel_pinned(f.ui, dock, "p2", &pinned));
        LNV_CHECK(!pinned);
        LNV_CHECK_OK(lnv_dock_space_is_panel_pinned(f.ui, dock, "p3", &pinned));
        LNV_CHECK(!pinned); /* p3 in first group's pinned was ignored */

        LNV_CHECK_EQ_INT(lnv_dock_space_load_layout(f.ui, dock, k_dup, strlen(k_dup)), LNV_ERR_INVALID_DATA);
        /* Atomic rollback kept p1 pinned! */
        LNV_CHECK_OK(lnv_dock_space_is_panel_pinned(f.ui, dock, "p1", &pinned));
        LNV_CHECK(pinned);

        /* Older JSON without "pinned" clears pins cleanly. */
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, dock, k_old, strlen(k_old)));
        LNV_CHECK_OK(lnv_dock_space_is_panel_pinned(f.ui, dock, "p1", &pinned));
        LNV_CHECK(!pinned);
    }

    /* Programmatic remove of a pinned panel still succeeds. */
    LNV_CHECK_OK(lnv_dock_space_set_panel_pinned(f.ui, dock, "p2", true));
    LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, dock, "p2"));
    LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, dock));

    lnv_strbuf_destroy(&js);
    dt_fx_fini_(&f);
}

/* ==== 5. TabView MRU Switcher Core, 150ms Delay, >12 Scroll, Click, Lost Ctrl, Esc, Focus ==== */

static void test_doc_tabs_tab_view_mru_switcher_core_and_edges(void)
{
    DtFx_ f;
    LnvNode box = {0u}, tv = {0u}, pages[16];
    DtTabRec_ rec;
    LnvUiTabSwitchTestState_ sw;
    int32_t sel = -1;
    uint32_t i;

    LNV_REQUIRE(dt_fx_init_ex_(&f, LNV_BUILTIN_THEME_LIGHT, false));
    memset(&rec, 0, sizeof(rec));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), box));
    LNV_CHECK_OK(lnv_node_on(f.ui, box, LNV_UI_EVENT_KEY_DOWN, 0u, dt_on_parent_key_, &rec, NULL));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(500.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(360.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, box, tv));
    LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_TAB_CHANGE, 0u, dt_on_tab_change_, &rec, NULL));

    for (i = 0u; i < 4u; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "Doc%u", i);
        pages[i] = dt_add_tab_(f.ui, tv, name, true, i == 3u, i == 1u);
    }
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tv, LNV_PROP_SELECTED_INDEX, 0));
    dt_step_(&f, 600.0f, 400.0f, 16);

    /* Default mode is LINEAR: switching tabs allocates 0 bytes for MRU list. */
    {
        LnvAllocStats st_before, st_after;
        lnv_tracking_allocator_stats(&f.tracker, &st_before);
        LNV_CHECK_OK(lnv_node_set_int(f.ui, tv, LNV_PROP_SELECTED_INDEX, 2));
        dt_step_(&f, 600.0f, 400.0f, 16);
        LNV_CHECK_OK(lnv_node_set_int(f.ui, tv, LNV_PROP_SELECTED_INDEX, 0));
        dt_step_(&f, 600.0f, 400.0f, 16);
        lnv_tracking_allocator_stats(&f.tracker, &st_after);
        LNV_CHECK_EQ_U64(st_after.total_count, st_before.total_count);
    }

    /* Runtime switch LINEAR -> MRU seeds from currently active page (0). Visit 2 -> MRU is [2, 0]. */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_MRU));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tv, LNV_PROP_SELECTED_INDEX, 2));
    dt_step_(&f, 600.0f, 400.0f, 16);
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
    dt_step_(&f, 600.0f, 400.0f, 16);

    /* Super+Tab is ignored (never opens MRU switcher). */
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_SUPER);
    dt_step_(&f, 600.0f, 400.0f, 16);
    LNV_CHECK(!lnv_uitsw_state_for_test_(f.ui, &sw));

    /* Fast tap Ctrl+Tab (< 150ms): NEVER shows popup, commits previous page (0) on Ctrl up, 1 onTabChange! */
    rec.change_count = 0u;
    f.announce_count = 0u;
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 600.0f, 400.0f, 50); /* 50ms < 150ms */
    LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw));
    LNV_CHECK(sw.active && !sw.shown && sw.count == 4u && sw.selected == 1u);
    LNV_CHECK_EQ_INT((int)rec.change_count, 0); /* highlight only, no switch yet */
    LNV_CHECK(lnv_ui_focused(f.ui).id == tv.id); /* popup never steals focus */
    LNV_CHECK(f.announce_count >= 1u && strstr(f.last_announce, "Doc0, 2 of 4") != NULL);
    dt_ctrl_up_(&f);
    dt_step_(&f, 600.0f, 400.0f, 16);
    LNV_CHECK(!lnv_uitsw_state_for_test_(f.ui, &sw));
    LNV_CHECK_EQ_INT((int)rec.change_count, 1);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tv, LNV_PROP_SELECTED_INDEX), 0); /* back to Doc0; MRU is now [0, 2, 3(pinned), 1] */

    /* Hold Ctrl >= 150ms: popup opens; repeated Tab/Shift+Tab moves highlight only; Escape cancels! */
    rec.change_count = 0u;
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 600.0f, 400.0f, 160);
    LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw));
    LNV_CHECK(sw.active && sw.shown && sw.popup_rect.w >= 160.0f && sw.popup_rect.h > 80.0f);
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL); /* selected -> 2 (Doc3 pinned) */
    dt_step_(&f, 600.0f, 400.0f, 16);
    LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw) && sw.selected == 2u);
    LNV_CHECK(strstr(f.last_announce, "Doc3, 3 of 4") != NULL);
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL | LNV_MOD_SHIFT); /* back -> 1 (Doc2) */
    dt_step_(&f, 600.0f, 400.0f, 16);
    LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw) && sw.selected == 1u);
    LNV_CHECK_EQ_INT((int)rec.change_count, 0);
    dt_key_down_(&f, LNV_KEY_ESCAPE, 0u);
    dt_step_(&f, 600.0f, 400.0f, 16);
    LNV_CHECK(!lnv_uitsw_state_for_test_(f.ui, &sw));
    LNV_CHECK_EQ_INT((int)rec.change_count, 0);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tv, LNV_PROP_SELECTED_INDEX), 0);

    /* Lost Ctrl key-up: non-Ctrl key commits highlighted page (Doc2) and passes the key through. */
    rec.parent_keys = 0u;
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 600.0f, 400.0f, 16);
    dt_key_down_(&f, (LnvKey)'x', 0u);
    dt_step_(&f, 600.0f, 400.0f, 16);
    LNV_CHECK(!lnv_uitsw_state_for_test_(f.ui, &sw));
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tv, LNV_PROP_SELECTED_INDEX), 2);
    LNV_CHECK_EQ_INT((int)rec.parent_keys, 1);
    LNV_CHECK(rec.last_parent_key == (LnvKey)'x');

    /* WINDOW_FOCUS_LOST cancels without switching. */
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 600.0f, 400.0f, 16);
    LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw));
    {
        LnvEvent blur;
        memset(&blur, 0, sizeof(blur));
        blur.type = LNV_EVENT_WINDOW_FOCUS_LOST;
        blur.timestamp_ns = f.now_ns;
        LNV_CHECK_OK(lnv_ui_push_event(f.ui, &blur));
    }
    dt_step_(&f, 600.0f, 400.0f, 16);
    LNV_CHECK(!lnv_uitsw_state_for_test_(f.ui, &sw));
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tv, LNV_PROP_SELECTED_INDEX), 2);
    (void)sel;

    /* > 12 pages (16 total): popup caps at 12 rows, scrolls with keys & wheel, click row commits! */
    for (i = 4u; i < 16u; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "Doc%u", i);
        pages[i] = dt_add_tab_(f.ui, tv, name, true, false, false);
    }
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
    dt_step_(&f, 600.0f, 520.0f, 16);
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 600.0f, 520.0f, 160);
    LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw));
    LNV_CHECK(sw.shown && sw.count == 16u);
    LNV_CHECK(sw.popup_rect.h <= 12.0f * 28.0f + 16.0f); /* max 12 visible rows */
    /* Step backward once to wrap to index 15 -> scroll_top advances so row 15 is visible! */
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL | LNV_MOD_SHIFT); /* 1 -> 0 */
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL | LNV_MOD_SHIFT); /* 0 -> 15 */
    dt_step_(&f, 600.0f, 520.0f, 16);
    LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw));
    LNV_CHECK_EQ_INT((int)sw.selected, 15);
    LNV_CHECK_EQ_INT((int)sw.scroll_top, 4);
    /* Wheel up scrolls back toward 0. */
    dt_ptr_(&f, LNV_EVENT_POINTER_WHEEL, sw.popup_rect.x + 20.0f, sw.popup_rect.y + 20.0f,
            0u, LNV_POINTER_MOUSE, 1.0f);
    dt_step_(&f, 600.0f, 520.0f, 16);
    LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw) && sw.scroll_top == 3u);
    /* Clicking row 0 (visual top row = index scroll_top = 3) commits immediately! */
    dt_ptr_(&f, LNV_EVENT_POINTER_DOWN, sw.popup_rect.x + 20.0f, sw.popup_rect.y + 16.0f,
            LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0.0f);
    dt_step_(&f, 600.0f, 520.0f, 16);
    LNV_CHECK(!lnv_uitsw_state_for_test_(f.ui, &sw));

    /* Clicking outside open popup cancels cleanly. */
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 600.0f, 520.0f, 160);
    LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw) && sw.shown);
    dt_ptr_(&f, LNV_EVENT_POINTER_DOWN, 2.0f, 2.0f, LNV_BUTTON_LEFT, LNV_POINTER_MOUSE, 0.0f);
    dt_step_(&f, 600.0f, 520.0f, 16);
    LNV_CHECK(!lnv_uitsw_state_for_test_(f.ui, &sw));

    /* <= 1 enabled page: Ctrl+Tab opens nothing and bubbles key to parent! */
    for (i = 1u; i < 16u; ++i) {
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, pages[i], LNV_PROP_TAB_VIEW_DISABLED, true));
    }
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tv, LNV_PROP_SELECTED_INDEX, 0));
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
    dt_step_(&f, 600.0f, 520.0f, 16);
    rec.parent_keys = 0u;
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 600.0f, 520.0f, 16);
    LNV_CHECK(!lnv_uitsw_state_for_test_(f.ui, &sw));
    LNV_CHECK_EQ_INT((int)rec.parent_keys, 1);

    dt_fx_fini_(&f);
}

/* ==== 6. Mid-Switch Hazards: Destroy Page/Widget/Ui, Hide, Disable, Detach, Viewport, Reenter = */

static void test_doc_tabs_switcher_mid_session_hazards(void)
{
    /* 6a. Page destroyed mid-switch, hidden, disabled, detached, viewport-moved, re-entrant onTabChange. */
    {
        DtFx_ f;
        LnvNode tv = {0u}, p[4], sec_root = {0u};
        LnvViewportId sec_vp = 0u;
        LnvUiViewportMetrics m;
        LnvUiTabSwitchTestState_ sw;
        DtTabRec_ rec;
        int32_t sel = -1;

        LNV_REQUIRE(dt_fx_init_ex_(&f, LNV_BUILTIN_THEME_LIGHT, false));
        memset(&rec, 0, sizeof(rec));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_MRU));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), tv));
        LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_TAB_CHANGE, 0u, dt_on_tab_change_, &rec, NULL));

        p[0] = dt_add_tab_(f.ui, tv, "A", true, false, false);
        p[1] = dt_add_tab_(f.ui, tv, "B", true, false, false);
        p[2] = dt_add_tab_(f.ui, tv, "C", true, false, false);
        p[3] = dt_add_tab_(f.ui, tv, "D", true, false, false);
        LNV_CHECK_OK(lnv_node_set_int(f.ui, tv, LNV_PROP_SELECTED_INDEX, 0));
        LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
        dt_step_(&f, 500.0f, 300.0f, 16);

        /* Start switcher: list is [A, B, C, D], selected=1 (B). Destroy B -> highlight falls on C (still index 1). */
        dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
        dt_step_(&f, 500.0f, 300.0f, 160);
        LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw) && sw.count == 4u && sw.selected == 1u);
        lnv_node_destroy(f.ui, p[1]);
        dt_step_(&f, 500.0f, 300.0f, 16);
        LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw) && sw.count == 3u && sw.selected == 1u);
        LNV_CHECK(strstr(f.last_announce, "C, 2 of 3") != NULL);

        /* Disable C mid-switch -> refresh prunes C, highlight lands on D (index 1 of 2). */
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, p[2], LNV_PROP_TAB_VIEW_DISABLED, true));
        dt_step_(&f, 500.0f, 300.0f, 16);
        LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw) && sw.count == 2u && sw.selected == 1u);
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, p[2], LNV_PROP_TAB_VIEW_DISABLED, false));

        /* Hiding TabView cancels switcher. */
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_HIDDEN));
        dt_step_(&f, 500.0f, 300.0f, 16);
        LNV_CHECK(!lnv_uitsw_state_for_test_(f.ui, &sw));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_VISIBLE));
        LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
        dt_step_(&f, 500.0f, 300.0f, 16);

        /* Disabling TabView cancels switcher. */
        dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
        dt_step_(&f, 500.0f, 300.0f, 16);
        LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, tv, LNV_PROP_ENABLED, false));
        dt_step_(&f, 500.0f, 300.0f, 16);
        LNV_CHECK(!lnv_uitsw_state_for_test_(f.ui, &sw));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, tv, LNV_PROP_ENABLED, true));
        LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
        dt_step_(&f, 500.0f, 300.0f, 16);

        /* Detaching and moving TabView to another viewport cancels switcher. */
        dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
        dt_step_(&f, 500.0f, 300.0f, 16);
        LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &sec_root) == LNV_OK);
        m = lnv_ui_viewport_metrics_default();
        m.width = 300.0f; m.height = 200.0f; m.content_scale = 1.0f;
        LNV_REQUIRE(lnv_ui_viewport_create_(f.ui, sec_root, "Sec", lnv_rect(0, 0, 300, 200), &m, &sec_vp) == LNV_OK);
        LNV_CHECK_OK(lnv_node_detach(f.ui, tv));
        LNV_CHECK(!lnv_uitsw_state_for_test_(f.ui, &sw)); /* cancelled immediately on detach */
        LNV_CHECK_OK(lnv_node_append(f.ui, sec_root, tv));
        dt_step_(&f, 500.0f, 300.0f, 16);
        LNV_CHECK_OK(lnv_node_detach(f.ui, tv));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), tv));
        LNV_CHECK_OK(lnv_ui_viewport_destroy_(f.ui, sec_vp, false));
        lnv_node_destroy(f.ui, sec_root);
        LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
        dt_step_(&f, 500.0f, 300.0f, 16);

        /* App switches page again inside onTabChange during commit: app's choice wins. */
        rec.reenter_mode = 1;
        rec.reenter_target_idx = 2; /* D (children are now A=0, C=1, D=2) */
        rec.reenter_node = tv;
        dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
        dt_step_(&f, 500.0f, 300.0f, 16);
        dt_ctrl_up_(&f);
        dt_step_(&f, 500.0f, 300.0f, 16);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tv, LNV_PROP_SELECTED_INDEX), 2);
        (void)sel;

        /* App destroys TabView inside onTabChange during commit: safe, zero UAF! */
        rec.reenter_mode = 2;
        rec.reenter_node = tv;
        dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
        dt_step_(&f, 500.0f, 300.0f, 16);
        dt_ctrl_up_(&f);
        dt_step_(&f, 500.0f, 300.0f, 16);
        LNV_CHECK(!lnv_uitsw_state_for_test_(f.ui, &sw));

        dt_fx_fini_(&f);
    }

    /* 6b. Entire LnvUi destroyed while switcher popup is open: zero leaks, zero UAF. */
    {
        DtFx_ f;
        LnvNode tv = {0u};
        LnvUiTabSwitchTestState_ sw;
        LNV_REQUIRE(dt_fx_init_ex_(&f, LNV_BUILTIN_THEME_LIGHT, false));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_MRU));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), tv));
        (void)dt_add_tab_(f.ui, tv, "One", false, false, false);
        (void)dt_add_tab_(f.ui, tv, "Two", false, false, false);
        LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
        dt_step_(&f, 400.0f, 240.0f, 16);
        dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
        dt_step_(&f, 400.0f, 240.0f, 160);
        LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw) && sw.shown);
        dt_fx_fini_(&f); /* asserts live_objects == 0 and live_allocs == 0 */
    }
}

/* ==== 7. DockSpace Default MRU Switcher Across Docked + Floating Panels ====================== */

typedef struct DtFloatHost_ {
    uint64_t next_id;
    LnvViewportId last_vp;
    uint32_t live;
} DtFloatHost_;

static LnvResult dt_fh_create_(void *user, const char *title, LnvRect bounds,
                               LnvViewportId vp, uint64_t *out_id)
{
    DtFloatHost_ *h = (DtFloatHost_ *)user;
    LNV_UNUSED(title);
    LNV_UNUSED(bounds);
    h->next_id++;
    h->last_vp = vp;
    h->live++;
    *out_id = h->next_id;
    return LNV_OK;
}

static void dt_fh_destroy_(void *user, uint64_t id)
{
    DtFloatHost_ *h = (DtFloatHost_ *)user;
    LNV_UNUSED(id);
    if (h->live > 0u) h->live--;
}

static void test_doc_tabs_dock_space_mru_default_and_floating(void)
{
    DtFx_ f;
    DtFloatHost_ fh;
    LnvUiHostServices hs;
    LnvNode dock = {0u}, p1 = {0u}, p2 = {0u}, p3 = {0u};
    LnvDockPanelDesc pd;
    LnvUiTabSwitchTestState_ sw;
    char act[64];
    size_t act_len = 0u;

    memset(&fh, 0, sizeof(fh));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &fh;
    hs.create_floating_window = dt_fh_create_;
    hs.destroy_floating_window = dt_fh_destroy_;
    LNV_REQUIRE(dt_fx_init_host_(&f, LNV_BUILTIN_THEME_DARK, false, &hs));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(520.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), dock));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "ed"; pd.title_utf8 = "Editor"; pd.content = p1; pd.pinned = true;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "log"; pd.title_utf8 = "Output"; pd.content = p2; pd.dirty = true;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &pd, "ed", LNV_DOCK_DROP_BOTTOM, 0.35f));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p3) == LNV_OK);
    {
        LnvNode tf = {0u};
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, p3, tf));
    }
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "insp"; pd.title_utf8 = "Inspector"; pd.content = p3;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &pd, "ed", LNV_DOCK_DROP_RIGHT, 0.35f));

    /* Float "insp", then activate "ed": MRU is now [ed, insp(floating), log]. */
    LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock, "insp", lnv_rect(40, 40, 260, 200)));
    LNV_CHECK_EQ_INT((int)fh.live, 1);
    LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "ed"));
    LNV_CHECK_OK(lnv_node_focus(f.ui, dock, LNV_FOCUS_PROGRAM));
    dt_step_(&f, 560.0f, 340.0f, 16);

    /* DockSpace defaults to MRU! First Ctrl+Tab highlights previous panel ("insp", floating!). */
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 560.0f, 340.0f, 160);
    LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw));
    LNV_CHECK(sw.shown && sw.count == 3u && sw.selected == 1u);
    LNV_CHECK(strstr(f.last_announce, "Inspector, 2 of 3") != NULL);
    dt_ctrl_up_(&f);
    dt_step_(&f, 560.0f, 340.0f, 16);
    LNV_CHECK(!lnv_uitsw_state_for_test_(f.ui, &sw));
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, act, sizeof(act), &act_len));
    LNV_CHECK(strcmp(act, "insp") == 0);
    LNV_CHECK(lnv_ui_active_viewport(f.ui) != LNV_VIEWPORT_MAIN);

    /* Remove highlighted panel mid-switch -> switcher immediately prunes it and advances highlight. */
    LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "ed"));
    LNV_CHECK_OK(lnv_node_focus(f.ui, dock, LNV_FOCUS_PROGRAM));
    dt_step_(&f, 560.0f, 340.0f, 16);
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 560.0f, 340.0f, 16);
    LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw) && sw.count == 3u && sw.selected == 1u);
    LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, dock, "insp"));
    dt_step_(&f, 560.0f, 340.0f, 16);
    LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw) && sw.count == 2u && sw.selected == 1u);
    LNV_CHECK(strstr(f.last_announce, "Output, 2 of 2") != NULL);
    dt_ctrl_up_(&f);
    dt_step_(&f, 560.0f, 340.0f, 16);
    LNV_CHECK_OK(lnv_dock_space_active_panel(f.ui, dock, act, sizeof(act), &act_len));
    LNV_CHECK(strcmp(act, "log") == 0);
    LNV_CHECK_EQ_INT((int)fh.live, 0);

    dt_fx_fini_(&f);
}

/* ==== 8. Two-Way Bindings for TabView selectedIndex & TabView.dirty ========================== */

typedef struct DtModelSub_ {
    bool active;
    char path[32];
    LnvModelChangedFn cb;
    void *user;
} DtModelSub_;

typedef struct DtModel_ {
    LnvModel base;
    int32_t sel;
    bool dirty0;
    DtModelSub_ subs[8];
    uint32_t writes;
} DtModel_;

static void dt_m_notify_(DtModel_ *dm, const char *path)
{
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        if (dm->subs[i].active && strcmp(dm->subs[i].path, path) == 0 && dm->subs[i].cb != NULL) {
            dm->subs[i].cb(dm->subs[i].user, path);
        }
    }
}

static LnvResult dt_m_get_(LnvModel *m, const char *path, LnvValue *out)
{
    const DtModel_ *dm = (const DtModel_ *)m;
    if (strcmp(path, "sel") == 0) {
        out->type = LNV_VALUE_INT32;
        out->u.i = dm->sel;
        return LNV_OK;
    }
    if (strcmp(path, "dirty0") == 0) {
        out->type = LNV_VALUE_BOOL;
        out->u.b = dm->dirty0;
        return LNV_OK;
    }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult dt_m_set_(LnvModel *m, const char *path, const LnvValue *val)
{
    DtModel_ *dm = (DtModel_ *)m;
    dm->writes++;
    if (strcmp(path, "sel") == 0 && val->type == LNV_VALUE_INT32) {
        dm->sel = val->u.i;
        dt_m_notify_(dm, "sel");
        return LNV_OK;
    }
    if (strcmp(path, "dirty0") == 0 && val->type == LNV_VALUE_BOOL) {
        dm->dirty0 = val->u.b;
        dt_m_notify_(dm, "dirty0");
        return LNV_OK;
    }
    return LNV_ERR_INVALID_ARGUMENT;
}

static LnvResult dt_m_sub_(LnvModel *m, const char *path, LnvModelChangedFn cb, void *user, uint64_t *out)
{
    DtModel_ *dm = (DtModel_ *)m;
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        if (!dm->subs[i].active) {
            dm->subs[i].active = true;
            snprintf(dm->subs[i].path, sizeof(dm->subs[i].path), "%s", path != NULL ? path : "");
            dm->subs[i].cb = cb;
            dm->subs[i].user = user;
            if (out != NULL) *out = (uint64_t)(i + 1u);
            return LNV_OK;
        }
    }
    return LNV_ERR_LIMIT_EXCEEDED;
}

static void dt_m_unsub_(LnvModel *m, uint64_t token)
{
    DtModel_ *dm = (DtModel_ *)m;
    if (token >= 1u && token <= 8u) dm->subs[token - 1u].active = false;
}

static const LnvModelVtbl k_dt_model_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl),
    dt_m_get_,
    dt_m_set_,
    dt_m_sub_,
    dt_m_unsub_
};

static void test_doc_tabs_tab_view_two_way_bindings(void)
{
    DtFx_ f;
    DtModel_ dm;
    LnvNode tv = {0u}, p0 = {0u}, p1 = {0u};
    LnvRect r_clean, r_dirty, c;
    bool dval = false;

    LNV_REQUIRE(dt_fx_init_ex_(&f, LNV_BUILTIN_THEME_LIGHT, false));
    memset(&dm, 0, sizeof(dm));
    dm.base.vtbl = &k_dt_model_vtbl_;
    dm.sel = 0;
    dm.dirty0 = false;

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(360.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_MRU));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), tv));

    p0 = dt_add_tab_(f.ui, tv, "FileA", false, true, false);
    p1 = dt_add_tab_(f.ui, tv, "FileB", true, false, false);
    {
        LnvBindingDesc bd = lnv_binding_desc_default();
        bd.model = &dm.base;
        bd.mode = LNV_BINDING_TWO_WAY;
        bd.path = "sel";
        LNV_CHECK_OK(lnv_node_bind(f.ui, tv, LNV_PROP_SELECTED_INDEX, &bd, NULL));
        bd.path = "dirty0";
        LNV_CHECK_OK(lnv_node_bind(f.ui, p0, LNV_PROP_TAB_VIEW_DIRTY, &bd, NULL));
    }
    dt_step_(&f, 400.0f, 220.0f, 16);

    /* Model toggles dirty0 -> pinned tab widens for inline dirty dot. */
    LNV_CHECK(dt_tab_rect_(f.ui, tv, 0u, &r_clean, &c));
    dm.dirty0 = true;
    dt_m_notify_(&dm, "dirty0");
    dt_step_(&f, 400.0f, 220.0f, 16);
    LNV_CHECK(dt_tab_rect_(f.ui, tv, 0u, &r_dirty, &c));
    LNV_CHECK(r_dirty.w > r_clean.w + 4.0f);
    dval = lnv_node_get_bool(f.ui, p0, LNV_PROP_TAB_VIEW_DIRTY);
    LNV_CHECK(dval);

    /* MRU Ctrl+Tab commit writes back to two-way `sel` binding. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
    dt_step_(&f, 400.0f, 220.0f, 16);
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 400.0f, 220.0f, 16);
    dt_ctrl_up_(&f);
    dt_step_(&f, 400.0f, 220.0f, 16);
    LNV_CHECK_EQ_INT(dm.sel, 1);

    /* Model updates sel back to 0 -> TabView switches back. */
    dm.sel = 0;
    dt_m_notify_(&dm, "sel");
    dt_step_(&f, 400.0f, 220.0f, 16);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tv, LNV_PROP_SELECTED_INDEX), 0);

    (void)p1;
    dt_fx_fini_(&f);
}

/* ==== 9. 500-Round Randomized Oracle for TabView (Pinned, Dirty, Disabled, Move, MRU) ======== */

typedef struct DtOraclePage_ {
    LnvNode handle;
    bool pinned;
    bool dirty;
    bool disabled;
} DtOraclePage_;

typedef struct DtOracle_ {
    DtOraclePage_ pages[16];
    uint32_t count;
    int32_t selected;
    LnvNode in_view;
    uint64_t mru[16];
    uint32_t mru_count;
    bool mru_mode;
} DtOracle_;

static uint32_t dt_rng_(uint32_t *s)
{
    *s = (*s) * 1664525u + 1013904223u;
    return *s;
}

static uint32_t dt_or_vis_to_page_(const DtOracle_ *o, uint32_t vis)
{
    uint32_t pass, i, seen = 0u;
    for (pass = 0u; pass < 2u; ++pass) {
        for (i = 0u; i < o->count; ++i) {
            if (o->pages[i].pinned == (pass == 0u)) {
                if (seen++ == vis) return i;
            }
        }
    }
    return o->count;
}

static uint32_t dt_or_page_to_vis_(const DtOracle_ *o, uint32_t pg)
{
    uint32_t tot_pin = 0u, pin_b = 0u, unp_b = 0u, i;
    for (i = 0u; i < o->count; ++i) {
        if (o->pages[i].pinned) tot_pin++;
        if (i < pg) {
            if (o->pages[i].pinned) pin_b++;
            else unp_b++;
        }
    }
    return o->pages[pg].pinned ? pin_b : (tot_pin + unp_b);
}

static int32_t dt_or_find_nearest_enabled_(const DtOracle_ *o, int32_t start_vis, int dir)
{
    int32_t cnt = (int32_t)o->count;
    int32_t v;
    if (cnt <= 0) return -1;
    if (dir >= 0) {
        for (v = start_vis < 0 ? 0 : start_vis; v < cnt; ++v) {
            uint32_t pg = dt_or_vis_to_page_(o, (uint32_t)v);
            if (!o->pages[pg].disabled) return (int32_t)pg;
        }
        for (v = (start_vis >= cnt ? cnt - 1 : start_vis - 1); v >= 0; --v) {
            uint32_t pg = dt_or_vis_to_page_(o, (uint32_t)v);
            if (!o->pages[pg].disabled) return (int32_t)pg;
        }
    } else {
        for (v = (start_vis >= cnt ? cnt - 1 : start_vis); v >= 0; --v) {
            uint32_t pg = dt_or_vis_to_page_(o, (uint32_t)v);
            if (!o->pages[pg].disabled) return (int32_t)pg;
        }
        for (v = start_vis < 0 ? 0 : start_vis + 1; v < cnt; ++v) {
            uint32_t pg = dt_or_vis_to_page_(o, (uint32_t)v);
            if (!o->pages[pg].disabled) return (int32_t)pg;
        }
    }
    return -1;
}

static int32_t dt_or_effective_(const DtOracle_ *o)
{
    int32_t raw = o->selected;
    if (o->count == 0u || raw < 0) return -1;
    if ((uint32_t)raw >= o->count) raw = (int32_t)(o->count - 1u);
    if (!o->pages[raw].disabled) return raw;
    return dt_or_find_nearest_enabled_(o, (int32_t)dt_or_page_to_vis_(o, (uint32_t)raw), +1);
}

static void dt_or_mru_touch_(DtOracle_ *o, uint64_t k)
{
    uint32_t i;
    if (!o->mru_mode || k == 0u) return;
    for (i = 0u; i < o->mru_count; ++i) {
        if (o->mru[i] == k) {
            if (i > 0u) {
                memmove(&o->mru[1], &o->mru[0], i * sizeof(uint64_t));
                o->mru[0] = k;
            }
            return;
        }
    }
    if (o->mru_count < 16u) {
        if (o->mru_count > 0u) memmove(&o->mru[1], &o->mru[0], o->mru_count * sizeof(uint64_t));
        o->mru[0] = k;
        o->mru_count++;
    }
}

static void dt_or_mru_remove_(DtOracle_ *o, uint64_t k)
{
    uint32_t i;
    for (i = 0u; i < o->mru_count; ++i) {
        if (o->mru[i] == k) {
            if (i + 1u < o->mru_count) {
                memmove(&o->mru[i], &o->mru[i + 1u], (o->mru_count - i - 1u) * sizeof(uint64_t));
            }
            o->mru_count--;
            return;
        }
    }
}

static uint32_t dt_or_build_mru_list_(const DtOracle_ *o, uint64_t *out)
{
    uint32_t cnt = 0u, i, j;
    int32_t eff = dt_or_effective_(o);
    if (eff >= 0) out[cnt++] = o->pages[eff].handle.id;
    for (i = 0u; i < o->mru_count; ++i) {
        uint64_t k = o->mru[i];
        bool ok = false, dup = false;
        for (j = 0u; j < o->count; ++j) {
            if (o->pages[j].handle.id == k && !o->pages[j].disabled) ok = true;
        }
        for (j = 0u; j < cnt; ++j) {
            if (out[j] == k) dup = true;
        }
        if (ok && !dup) out[cnt++] = k;
    }
    for (i = 0u; i < o->count; ++i) {
        uint32_t pg = dt_or_vis_to_page_(o, i);
        uint64_t k = o->pages[pg].handle.id;
        bool dup = false;
        if (o->pages[pg].disabled) continue;
        for (j = 0u; j < cnt; ++j) {
            if (out[j] == k) dup = true;
        }
        if (!dup) out[cnt++] = k;
    }
    return cnt;
}

static int32_t dt_or_index_of_(const DtOracle_ *o, LnvNode h)
{
    uint32_t i;
    if (h.id == 0u) return -1;
    for (i = 0u; i < o->count; ++i) {
        if (o->pages[i].handle.id == h.id) return (int32_t)i;
    }
    return -1;
}

static void test_doc_tabs_tab_view_randomized_oracle(void)
{
    DtFx_ f;
    LnvNode tv = {0u};
    DtOracle_ o;
    DtTabRec_ rec;
    uint32_t seed = 0x5A17C0DEu;
    uint32_t round, next_id = 1u;
    int32_t last_sel = 0;

    LNV_REQUIRE(dt_fx_init_ex_(&f, LNV_BUILTIN_THEME_LIGHT, false));
    memset(&o, 0, sizeof(o));
    memset(&rec, 0, sizeof(rec));
    o.selected = 0;
    o.mru_mode = true;

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(520.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_MRU));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), tv));
    LNV_CHECK_OK(lnv_node_on(f.ui, tv, LNV_UI_EVENT_TAB_CHANGE, 0u, dt_on_tab_change_, &rec, NULL));

    /* Seed 4 initial tabs. */
    for (round = 0u; round < 4u; ++round) {
        char title[16];
        snprintf(title, sizeof(title), "P%u", next_id++);
        o.pages[o.count].handle = dt_add_tab_(f.ui, tv, title, true, round == 1u, round == 2u);
        o.pages[o.count].pinned = (round == 1u);
        o.pages[o.count].dirty = (round == 2u);
        o.pages[o.count].disabled = false;
        o.count++;
    }
    LNV_CHECK_OK(lnv_node_set_int(f.ui, tv, LNV_PROP_SELECTED_INDEX, 0));
    dt_step_(&f, 600.0f, 300.0f, 16);
    o.selected = 0;
    last_sel = 0;
    o.in_view = o.pages[0].handle;
    dt_or_mru_touch_(&o, o.in_view.id);

    for (round = 0u; round < 500u; ++round) {
        uint32_t op = dt_rng_(&seed) % 9u;
        uint32_t exp_changes = 0u;
        int32_t exp_old = -1, exp_new = -1;
        rec.change_count = 0u;

        if (op == 0u && o.count < 10u) {
            /* Insert at random position [0..count]: TabView keeps `in_view` visible and syncs selectedIndex to it. */
            uint32_t pos = dt_rng_(&seed) % (o.count + 1u);
            bool pin = (dt_rng_(&seed) % 3u) == 0u;
            bool dty = (dt_rng_(&seed) % 2u) == 0u;
            LnvNode p = {0u}, before = {0u};
            char title[16];
            snprintf(title, sizeof(title), "P%u", next_id++);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(f.ui, p, LNV_PROP_TAB_VIEW_TITLE, title));
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, p, LNV_PROP_TAB_VIEW_CLOSABLE, true));
            if (pin) LNV_CHECK_OK(lnv_node_set_bool(f.ui, p, LNV_PROP_TAB_VIEW_PINNED, true));
            if (dty) LNV_CHECK_OK(lnv_node_set_bool(f.ui, p, LNV_PROP_TAB_VIEW_DIRTY, true));
            if (pos < o.count) before = o.pages[pos].handle;
            LNV_CHECK_OK(lnv_node_insert_before(f.ui, tv, p, before));

            if (pos < o.count) memmove(&o.pages[pos + 1u], &o.pages[pos], (o.count - pos) * sizeof(DtOraclePage_));
            o.pages[pos].handle = p;
            o.pages[pos].pinned = pin;
            o.pages[pos].dirty = dty;
            o.pages[pos].disabled = false;
            o.count++;
            if (o.in_view.id != 0u) {
                int32_t now = dt_or_index_of_(&o, o.in_view);
                if (now >= 0 && now != last_sel) {
                    exp_changes = 1u;
                    exp_old = last_sel;
                    exp_new = now;
                    o.selected = now;
                    last_sel = now;
                }
            }
        } else if (op == 1u && o.count > 2u) {
            /* Destroy random page: follows `in_view` if intact, else nearest enabled from removed tab's visual slot. */
            uint32_t idx = dt_rng_(&seed) % o.count;
            LnvNode dead = o.pages[idx].handle;
            bool was_viewed = (o.in_view.id != 0u && o.in_view.id == dead.id);
            uint32_t rem_vis = dt_or_page_to_vis_(&o, idx);
            int32_t next_sel;
            lnv_node_destroy(f.ui, dead);
            dt_or_mru_remove_(&o, dead.id);
            if (idx + 1u < o.count) {
                memmove(&o.pages[idx], &o.pages[idx + 1u], (o.count - idx - 1u) * sizeof(DtOraclePage_));
            }
            o.count--;
            if (o.count == 0u) {
                next_sel = -1;
            } else if (was_viewed) {
                next_sel = dt_or_find_nearest_enabled_(&o, (int32_t)rem_vis, +1);
            } else if (o.in_view.id != 0u) {
                next_sel = dt_or_index_of_(&o, o.in_view);
                if (next_sel < 0) next_sel = dt_or_find_nearest_enabled_(&o, (int32_t)idx, +1);
            } else {
                next_sel = ((int32_t)idx < last_sel) ? (last_sel - 1) : last_sel;
            }
            if (was_viewed || next_sel != last_sel) {
                exp_changes = 1u;
                exp_old = last_sel;
                exp_new = next_sel;
                o.selected = next_sel;
                last_sel = next_sel;
            }
        } else if (op == 2u && o.count >= 2u) {
            /* Move page via LnvUiTabHooks_.move_page: follows `in_view` (ui.tabs.move_and_a_disabled_page). */
            uint32_t from = dt_rng_(&seed) % o.count;
            uint32_t before_i = dt_rng_(&seed) % (o.count + 1u);
            LnvNode before = before_i < o.count ? o.pages[before_i].handle : (LnvNode){0u};
            LnvNode moved = o.pages[from].handle;
            LNV_CHECK_OK(f.ui->kind.tab_view->move_page(f.ui, tv, moved, before));
            if (before_i != from && before_i != from + 1u) {
                DtOraclePage_ tmp = o.pages[from];
                uint32_t dst = before_i > from ? before_i - 1u : before_i;
                if (dst > from) {
                    memmove(&o.pages[from], &o.pages[from + 1u], (dst - from) * sizeof(DtOraclePage_));
                } else {
                    memmove(&o.pages[dst + 1u], &o.pages[dst], (from - dst) * sizeof(DtOraclePage_));
                }
                o.pages[dst] = tmp;
                if (o.in_view.id != 0u) {
                    int32_t now = dt_or_index_of_(&o, o.in_view);
                    if (now >= 0 && (now != last_sel || now != o.selected)) {
                        if (now != last_sel) {
                            exp_changes = 1u;
                            exp_old = last_sel;
                            exp_new = now;
                        }
                        o.selected = now;
                        last_sel = now;
                    }
                }
            }
        } else if (op == 3u && o.count > 0u) {
            /* Toggle pinned on random page (child index & selectedIndex never change!). */
            uint32_t idx = dt_rng_(&seed) % o.count;
            o.pages[idx].pinned = !o.pages[idx].pinned;
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, o.pages[idx].handle, LNV_PROP_TAB_VIEW_PINNED, o.pages[idx].pinned));
        } else if (op == 4u && o.count > 0u) {
            /* Toggle dirty on random page. */
            uint32_t idx = dt_rng_(&seed) % o.count;
            o.pages[idx].dirty = !o.pages[idx].dirty;
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, o.pages[idx].handle, LNV_PROP_TAB_VIEW_DIRTY, o.pages[idx].dirty));
        } else if (op == 5u && o.count > 0u) {
            /* Toggle disabled on random page (KI-2137: selectedIndex never changes, in_view falls back). */
            uint32_t idx = dt_rng_(&seed) % o.count;
            o.pages[idx].disabled = !o.pages[idx].disabled;
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, o.pages[idx].handle, LNV_PROP_TAB_VIEW_DISABLED, o.pages[idx].disabled));
        } else if (op == 6u && o.count > 0u) {
            /* Select random enabled page via selectedIndex. */
            uint32_t idx = dt_rng_(&seed) % o.count;
            if (!o.pages[idx].disabled && (int32_t)idx != o.selected) {
                if ((int32_t)idx != last_sel) {
                    exp_changes = 1u;
                    exp_old = last_sel;
                    exp_new = (int32_t)idx;
                }
                o.selected = (int32_t)idx;
                last_sel = (int32_t)idx;
                LNV_CHECK_OK(lnv_node_set_int(f.ui, tv, LNV_PROP_SELECTED_INDEX, o.selected));
            }
        } else if (op == 7u && o.count >= 2u && o.mru_mode) {
            /* MRU Ctrl+Tab (1..3 steps) + commit or cancel, verifying MRU order against oracle! */
            uint64_t list[16];
            uint32_t lcnt = dt_or_build_mru_list_(&o, list);
            if (lcnt >= 2u) {
                uint32_t steps = 1u + (dt_rng_(&seed) % 3u);
                bool commit = (dt_rng_(&seed) % 4u) != 0u;
                uint32_t s, target_idx = steps % lcnt;
                LnvUiTabSwitchTestState_ sw;
                LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));
                dt_step_(&f, 600.0f, 300.0f, 16);
                for (s = 0u; s < steps; ++s) {
                    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
                    dt_step_(&f, 600.0f, 300.0f, 16);
                }
                LNV_CHECK(lnv_uitsw_state_for_test_(f.ui, &sw));
                LNV_CHECK_EQ_INT((int)sw.count, (int)lcnt);
                LNV_CHECK_EQ_INT((int)sw.selected, (int)target_idx);
                if (commit) {
                    uint64_t tk = list[target_idx];
                    uint32_t k;
                    dt_ctrl_up_(&f);
                    dt_step_(&f, 600.0f, 300.0f, 16);
                    for (k = 0u; k < o.count; ++k) {
                        if (o.pages[k].handle.id == tk) {
                            if ((int32_t)k != last_sel) {
                                exp_changes = 1u; exp_old = last_sel; exp_new = (int32_t)k;
                            }
                            o.selected = (int32_t)k;
                            last_sel = (int32_t)k;
                            break;
                        }
                    }
                } else {
                    dt_key_down_(&f, LNV_KEY_ESCAPE, 0u);
                    dt_step_(&f, 600.0f, 300.0f, 16);
                }
            }
        } else if (op == 8u) {
            /* Toggle tabSwitchMode between MRU and LINEAR. */
            o.mru_mode = !o.mru_mode;
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_TAB_SWITCH_MODE,
                                           o.mru_mode ? LNV_PROP_TAB_SWITCH_MODE_MRU : LNV_PROP_TAB_SWITCH_MODE_LINEAR));
            o.mru_count = 0u;
            if (o.mru_mode) {
                int32_t eff = dt_or_effective_(&o);
                if (eff >= 0) dt_or_mru_touch_(&o, o.pages[eff].handle.id);
            }
        }

        dt_step_(&f, 600.0f, 300.0f, 16);
        {
            int32_t eff = dt_or_effective_(&o);
            o.in_view = eff >= 0 ? o.pages[eff].handle : (LnvNode){0u};
            if (eff >= 0) {
                last_sel = eff;
                dt_or_mru_touch_(&o, o.in_view.id);
            } else {
                last_sel = -1;
            }
        }

        /* Verify ALL invariants against oracle every single round! */
        {
            const LnvUiNode_ *tvn = lnv_ui_get_node_(f.ui, tv);
            int32_t got_sel = -99;
            uint32_t v;
            LNV_CHECK_EQ_INT((int)tvn->child_count, (int)o.count);
            got_sel = lnv_node_get_int(f.ui, tv, LNV_PROP_SELECTED_INDEX);
            if (got_sel != o.selected) {
                lnv_test_failf(__FILE__, __LINE__, "round=%u op=%u got_sel=%d o.selected=%d last_sel=%d",
                               round, op, got_sel, o.selected, last_sel);
                break;
            }
            if (rec.change_count != exp_changes) {
                lnv_test_failf(__FILE__, __LINE__, "round=%u op=%u changes=%u exp=%u",
                               round, op, rec.change_count, exp_changes);
                break;
            }
            if (exp_changes == 1u) {
                LNV_CHECK_EQ_INT(rec.last_old, exp_old);
                LNV_CHECK_EQ_INT(rec.last_new, exp_new);
            }
            for (v = 0u; v < o.count; ++v) {
                uint32_t exp_pg = dt_or_vis_to_page_(&o, v);
                uint32_t got_pg = lnv_w_tab_view_visual_to_page_(f.ui, tvn, v);
                LNV_CHECK_EQ_INT((int)got_pg, (int)exp_pg);
                LNV_CHECK_EQ_INT((int)lnv_w_tab_view_page_to_visual_(f.ui, tvn, exp_pg), (int)v);
            }
            /* Verify exactly the oracle's viewed page is visible (not HIDDEN_BY_PARENT). */
            for (v = 0u; v < o.count; ++v) {
                const LnvUiNode_ *pn = lnv_ui_get_node_(f.ui, o.pages[v].handle);
                bool shown = (pn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u;
                LNV_CHECK(shown == (o.in_view.id != 0u && o.pages[v].handle.id == o.in_view.id));
            }
        }
    }

    dt_fx_fini_(&f);
}

/* ==== 10. What the Switcher Says ============================================================= */

/* The place in the list is said in the language of the application, a title without end is cut between two characters, and a page without
 * a title has no name of ours. */
static void test_doc_tabs_switcher_announcement(void)
{
    static const LnvUiStringEntry k_zh = {LNV_UI_STR_TAB_POSITION, "\xE7\xAC\xAC {0} \xE4\xB8\xAA\xEF\xBC\x8C\xE5\x85\xB1 {1} \xE4\xB8\xAA"};
    DtFx_ f;
    LnvNode tv = {0u};
    char title[1u + 150u * 3u + 1u], want[512];
    uint32_t i;

    LNV_REQUIRE(dt_fx_init_ex_(&f, LNV_BUILTIN_THEME_LIGHT, false));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tv, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_MRU));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), tv));
    title[0] = 'a';
    for (i = 0u; i < 150u; ++i) memcpy(&title[1u + i * 3u], "\xE6\x98\xAF", 3u);
    title[sizeof(title) - 1u] = '\0';
    (void)dt_add_tab_(f.ui, tv, "One", true, false, false);
    (void)dt_add_tab_(f.ui, tv, title, true, false, false);
    (void)dt_add_tab_(f.ui, tv, "", true, false, false);
    LNV_CHECK_OK(lnv_ui_set_string_overrides(f.ui, &k_zh, 1u));
    dt_step_(&f, 600.0f, 300.0f, 16);
    LNV_CHECK_OK(lnv_node_focus(f.ui, tv, LNV_FOCUS_PROGRAM));

    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 600.0f, 300.0f, 16);
    memcpy(want, title, 298u); /* 300 would be in the middle of one */
    (void)snprintf(want + 298u, sizeof(want) - 298u, ", %s", "\xE7\xAC\xAC 2 \xE4\xB8\xAA\xEF\xBC\x8C\xE5\x85\xB1 3 \xE4\xB8\xAA");
    LNV_CHECK(strcmp(f.last_announce, want) == 0);

    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 600.0f, 300.0f, 16);
    LNV_CHECK(strcmp(f.last_announce, "\xE7\xAC\xAC 3 \xE4\xB8\xAA\xEF\xBC\x8C\xE5\x85\xB1 3 \xE4\xB8\xAA") == 0);
    dt_key_down_(&f, LNV_KEY_ESCAPE, 0u);
    dt_fx_fini_(&f);
}

/* ==== 11. OOM Sweep Across Pin, Dirty, JSON "pinned" & MRU Switcher ========================== */

static void test_doc_tabs_oom_sweep(void)
{
    int64_t fail_at;
    uint32_t ok_runs = 0u;
    /* First run with fail_at == -1 (no injection) to find exact allocation count N, then sweep
     * every single allocation after UI creation (the pin/dirty/JSON/switcher steps). */
    for (fail_at = 0; fail_at <= 250; ++fail_at) {
        LnvTrackingAllocator tr;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvNode tv = {0u}, dock = {0u}, p1 = {0u}, p2 = {0u}, c1 = {0u}, c2 = {0u};
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvResult r;
        bool reached_end = false;

        lnv_tracking_allocator_init(&tr, lnv_default_allocator());
        cd.allocator = &tr.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(
            ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
        /* Inject OOM strictly across the document-tabs / DockSpace JSON / MRU switcher allocations. */
        lnv_tracking_allocator_fail_after(&tr, fail_at);
        r = lnv_node_create(ui, LNV_WIDGET_TAB_VIEW, &tv);
        if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), tv);
        if (r == LNV_OK) r = lnv_node_set_enum(ui, tv, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_MRU);
        if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_PANEL, &p1);
        if (r == LNV_OK) r = lnv_node_set_string(ui, p1, LNV_PROP_TAB_VIEW_TITLE, "One");
        if (r == LNV_OK) r = lnv_node_set_bool(ui, p1, LNV_PROP_TAB_VIEW_PINNED, true);
        if (r == LNV_OK) r = lnv_node_set_bool(ui, p1, LNV_PROP_TAB_VIEW_DIRTY, true);
        if (r == LNV_OK) r = lnv_node_append(ui, tv, p1);
        if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_PANEL, &p2);
        if (r == LNV_OK) r = lnv_node_set_string(ui, p2, LNV_PROP_TAB_VIEW_TITLE, "Two");
        if (r == LNV_OK) r = lnv_node_append(ui, tv, p2);
        if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock);
        if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), dock);
        if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_PANEL, &c1);
        if (r == LNV_OK) {
            LnvDockPanelDesc pd = lnv_dock_panel_desc_default();
            pd.panel_id = "d1"; pd.title_utf8 = "D1"; pd.content = c1; pd.pinned = true; pd.dirty = true;
            r = lnv_dock_space_add_panel(ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f);
            if (r != LNV_OK) (void)lnv_node_destroy(ui, c1);
        }
        if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_PANEL, &c2);
        if (r == LNV_OK) {
            LnvDockPanelDesc pd = lnv_dock_panel_desc_default();
            pd.panel_id = "d2"; pd.title_utf8 = "D2"; pd.content = c2;
            r = lnv_dock_space_add_panel(ui, dock, &pd, "d1", LNV_DOCK_DROP_CENTER, 0.5f);
            if (r != LNV_OK) (void)lnv_node_destroy(ui, c2);
        }
        if (r == LNV_OK) {
            LnvStrBuf js;
            lnv_strbuf_init(&js, &tr.iface);
            if (lnv_dock_space_save_layout(ui, dock, &js) == LNV_OK) {
                (void)lnv_dock_space_load_layout(ui, dock, lnv_strbuf_cstr(&js), js.len);
            }
            lnv_strbuf_destroy(&js);
            (void)lnv_node_focus(ui, tv, LNV_FOCUS_PROGRAM);
            fi.width = 400.0f; fi.height = 300.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
            if (lnv_ui_begin_frame(ui, &fi) == LNV_OK) (void)lnv_ui_update(ui);
            {
                LnvEvent ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_KEY_DOWN;
                ev.timestamp_ns = fi.time_ns;
                ev.u.key.key = LNV_KEY_TAB;
                ev.u.key.mods = LNV_MOD_CTRL;
                (void)lnv_ui_push_event(ui, &ev);
                fi.time_ns = 200 * LNV_NS_PER_MS;
                if (lnv_ui_begin_frame(ui, &fi) == LNV_OK) (void)lnv_ui_update(ui);
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_KEY_UP;
                ev.timestamp_ns = fi.time_ns;
                ev.u.key.key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LCTRL);
                ev.u.key.scancode = LNV_SCANCODE_LCTRL;
                (void)lnv_ui_push_event(ui, &ev);
                fi.time_ns = 220 * LNV_NS_PER_MS;
                if (lnv_ui_begin_frame(ui, &fi) == LNV_OK) {
                    if (lnv_ui_update(ui) == LNV_OK) reached_end = true;
                }
            }
        }
        {
            LnvAllocStats st;
            bool clean;
            lnv_tracking_allocator_stats(&tr, &st);
            clean = (reached_end && st.failed_count == 0u);
            if (clean) ok_runs++;
            if (ui != NULL) lnv_ui_destroy(ui);
            LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
            lnv_context_destroy(ctx);
            lnv_tracking_allocator_stats(&tr, &st);
            LNV_CHECK_EQ_U64(st.live_count, 0u);
            lnv_tracking_allocator_destroy(&tr);
            if (clean) break;
        }
    }
    LNV_CHECK(ok_runs >= 1u);
}

/* ==== 12. Workbench API Additions (RFC-0028 §8.5) ============================================ */

typedef struct DtTitleFloatHost_ {
    uint64_t next_id;
    uint32_t live;
    uint32_t title_calls;
    uint64_t last_title_win_id;
    char last_title[300];
    LnvUi *destroy_ui;
    LnvNode destroy_node;
} DtTitleFloatHost_;

static LnvResult dt_tfh_create_(void *user, const char *title, LnvRect bounds,
                                LnvViewportId vp, uint64_t *out_id)
{
    DtTitleFloatHost_ *h = (DtTitleFloatHost_ *)user;
    LNV_UNUSED(bounds);
    LNV_UNUSED(vp);
    h->next_id++;
    h->live++;
    snprintf(h->last_title, sizeof(h->last_title), "%s", title != NULL ? title : "");
    *out_id = h->next_id;
    return LNV_OK;
}

static void dt_tfh_destroy_(void *user, uint64_t id)
{
    DtTitleFloatHost_ *h = (DtTitleFloatHost_ *)user;
    LNV_UNUSED(id);
    if (h->live > 0u) h->live--;
}

static void dt_tfh_set_title_(void *user, uint64_t id, const char *title)
{
    DtTitleFloatHost_ *h = (DtTitleFloatHost_ *)user;
    h->title_calls++;
    h->last_title_win_id = id;
    snprintf(h->last_title, sizeof(h->last_title), "%s", title != NULL ? title : "");
    if (h->destroy_ui != NULL && h->destroy_node.id != 0u) {
        LnvNode target = h->destroy_node;
        h->destroy_node.id = 0u;
        (void)lnv_node_destroy(h->destroy_ui, target);
    }
}

static const char *dt_find_tab_sem_name_(const LnvUi *ui, LnvNode dock, LnvNode content)
{
    LnvSemanticId kids[32];
    uint32_t kcnt = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(dock), kids, 32u);
    uint32_t i;
    for (i = 0u; i < kcnt; ++i) {
        LnvSemanticInfo info;
        memset(&info, 0, sizeof(info));
        info.size = (uint32_t)sizeof(info);
        if (lnv_ui_semantic_info(ui, kids[i], &info) == LNV_OK &&
            info.base.role == LNV_ROLE_TAB && info.controls.node.id == content.id) {
            return info.base.name;
        }
    }
    return NULL;
}

static void test_doc_tabs_dock_space_title_and_floating_sync(void)
{
    DtFx_ f;
    DtTitleFloatHost_ fh;
    LnvUiHostServices hs;
    LnvNode dock = {0u}, p1 = {0u}, p2 = {0u};
    LnvDockPanelDesc pd;
    char buf[300];
    size_t out_len = 99u;
    LnvStrBuf js;
    const char *sname;

    memset(&fh, 0, sizeof(fh));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &fh;
    hs.create_floating_window = dt_tfh_create_;
    hs.destroy_floating_window = dt_tfh_destroy_;
    hs.set_floating_window_title = dt_tfh_set_title_;
    LNV_REQUIRE(dt_fx_init_host_(&f, LNV_BUILTIN_THEME_LIGHT, false, &hs));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(480.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(260.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), dock));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "doc_a";
    pd.title_utf8 = "Alpha.c";
    pd.content = p1;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "doc_b";
    pd.title_utf8 = NULL;
    pd.content = p2;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &pd, "doc_a", LNV_DOCK_DROP_CENTER, 0.5f));
    dt_step_(&f, 520.0f, 300.0f, 16);

    /* Query explicit title vs unset (NULL -> "" len 0, semantics shows panel_id). */
    LNV_CHECK_OK(lnv_dock_space_panel_title(f.ui, dock, "doc_a", buf, sizeof(buf), &out_len));
    LNV_CHECK(strcmp(buf, "Alpha.c") == 0 && out_len == 7u);
    LNV_CHECK_OK(lnv_dock_space_panel_title(f.ui, dock, "doc_b", buf, sizeof(buf), &out_len));
    LNV_CHECK(strcmp(buf, "") == 0 && out_len == 0u);
    sname = dt_find_tab_sem_name_(f.ui, dock, p2);
    LNV_REQUIRE(sname != NULL);
    LNV_CHECK(strcmp(sname, "doc_b") == 0);

    /* Change title -> updates query, semantics name, NAME_CHANGED event, MRU switcher, NOT layout JSON. */
    f.name_changed_count = 0u;
    LNV_CHECK_OK(lnv_dock_space_set_panel_title(f.ui, dock, "doc_a", "\xE6\x96\x87\xE6\xA1\xA3" "A")); /* "文档A" (7 bytes) */
    dt_step_(&f, 520.0f, 300.0f, 16);
    LNV_CHECK(f.name_changed_count >= 1u);
    sname = dt_find_tab_sem_name_(f.ui, dock, p1);
    LNV_REQUIRE(sname != NULL);
    LNV_CHECK(strcmp(sname, "\xE6\x96\x87\xE6\xA1\xA3" "A") == 0);

    /* UTF-8 boundary truncation + buf_cap == 0 contract matching lnv_dock_space_active_panel. */
    out_len = 99u;
    LNV_CHECK_EQ_INT(lnv_dock_space_panel_title(f.ui, dock, "doc_a", buf, 5u, &out_len), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(out_len, 3u); /* backed up cleanly to first 3-byte codepoint */
    LNV_CHECK(strcmp(buf, "\xE6\x96\x87") == 0);
    out_len = 99u;
    LNV_CHECK_EQ_INT(lnv_dock_space_panel_title(f.ui, dock, "doc_a", NULL, 0u, &out_len), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(out_len, 0u);
    LNV_CHECK_EQ_INT(lnv_dock_space_panel_title(f.ui, dock, "missing", buf, sizeof(buf), &out_len), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_dock_space_panel_title(f.ui, dock, NULL, buf, sizeof(buf), &out_len), LNV_ERR_INVALID_ARGUMENT);

    /* Validation errors preserve existing title. */
    {
        char too_long[LNV_DOCK_MAX_TITLE_BYTES + 2u];
        memset(too_long, 'x', sizeof(too_long) - 1u);
        too_long[sizeof(too_long) - 1u] = '\0';
        LNV_CHECK_EQ_INT(lnv_dock_space_set_panel_title(f.ui, dock, "doc_a", too_long), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_dock_space_set_panel_title(f.ui, dock, "doc_a", "\xFF\xFE"), LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_INT(lnv_dock_space_set_panel_title(f.ui, dock, "missing", "ok"), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(lnv_dock_space_set_panel_title(f.ui, dock, NULL, "ok"), LNV_ERR_INVALID_ARGUMENT);
    }
    LNV_CHECK_OK(lnv_dock_space_panel_title(f.ui, dock, "doc_a", buf, sizeof(buf), &out_len));
    LNV_CHECK(strcmp(buf, "\xE6\x96\x87\xE6\xA1\xA3" "A") == 0);

    /* Title is NOT serialized in layout JSON. */
    LNV_CHECK_OK(lnv_dock_space_set_panel_title(f.ui, dock, "doc_a", "SavedAsUniqueTitle.c"));
    lnv_strbuf_init(&js, lnv_default_allocator());
    LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, dock, &js));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&js), "SavedAsUniqueTitle.c") == NULL);
    lnv_strbuf_destroy(&js);

    /* MRU switcher reflects updated title. */
    LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "doc_a"));
    LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, dock, "doc_b"));
    LNV_CHECK_OK(lnv_node_focus(f.ui, dock, LNV_FOCUS_PROGRAM));
    dt_step_(&f, 520.0f, 300.0f, 16);
    f.last_announce[0] = '\0';
    dt_key_down_(&f, LNV_KEY_TAB, LNV_MOD_CTRL);
    dt_step_(&f, 520.0f, 300.0f, 160);
    LNV_CHECK(strstr(f.last_announce, "SavedAsUniqueTitle.c") != NULL);
    dt_key_down_(&f, LNV_KEY_ESCAPE, 0u);
    dt_step_(&f, 520.0f, 300.0f, 16);

    /* Floating window title sync + clear-to-panel_id + no-op on same value. */
    LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, dock, "doc_a", lnv_rect(30, 30, 260, 180)));
    LNV_CHECK(strcmp(fh.last_title, "SavedAsUniqueTitle.c") == 0);
    fh.title_calls = 0u;
    LNV_CHECK_OK(lnv_dock_space_set_panel_title(f.ui, dock, "doc_a", "SavedAsUniqueTitle.c"));
    LNV_CHECK_EQ_INT((int)fh.title_calls, 0);
    LNV_CHECK_OK(lnv_dock_space_set_panel_title(f.ui, dock, "doc_a", "RenamedFloat.c"));
    LNV_CHECK_EQ_INT((int)fh.title_calls, 1);
    LNV_CHECK(strcmp(fh.last_title, "RenamedFloat.c") == 0);
    LNV_CHECK_OK(lnv_dock_space_set_panel_title(f.ui, dock, "doc_a", NULL));
    LNV_CHECK_EQ_INT((int)fh.title_calls, 2);
    LNV_CHECK(strcmp(fh.last_title, "doc_a") == 0);
    LNV_CHECK_OK(lnv_dock_space_panel_title(f.ui, dock, "doc_a", buf, sizeof(buf), &out_len));
    LNV_CHECK(strcmp(buf, "") == 0 && out_len == 0u);

    /* OOM atomic rollback keeps existing title intact. */
    LNV_CHECK_OK(lnv_dock_space_set_panel_title(f.ui, dock, "doc_a", "BeforeOom.c"));
    lnv_tracking_allocator_fail_after(&f.tracker, 0u);
    LNV_CHECK_EQ_INT(lnv_dock_space_set_panel_title(f.ui, dock, "doc_a", "AfterOom.c"), LNV_ERR_OUT_OF_MEMORY);
    lnv_tracking_allocator_fail_after(&f.tracker, SIZE_MAX);
    LNV_CHECK_OK(lnv_dock_space_panel_title(f.ui, dock, "doc_a", buf, sizeof(buf), &out_len));
    LNV_CHECK(strcmp(buf, "BeforeOom.c") == 0);

    /* Re-entrant host callback destroying dock during set_floating_window_title must not crash or leak. */
    fh.destroy_ui = f.ui;
    fh.destroy_node = dock;
    LNV_CHECK_OK(lnv_dock_space_set_panel_title(f.ui, dock, "doc_a", "Boom.c"));
    LNV_CHECK_EQ_INT((int)fh.live, 0);

    dt_fx_fini_(&f);
}

static uint32_t dt_count_diff_px_(const uint8_t *rgba, uint32_t pitch, uint32_t W, uint32_t H,
                                  uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, const uint8_t bg[3])
{
    uint32_t x, y, cnt = 0u;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    for (y = y0; y < y1; ++y) {
        const uint8_t *row = rgba + (size_t)y * pitch;
        for (x = x0; x < x1; ++x) {
            int dr = (int)row[x * 4u + 0u] - (int)bg[0];
            int dg = (int)row[x * 4u + 1u] - (int)bg[1];
            int db = (int)row[x * 4u + 2u] - (int)bg[2];
            if (dr < 0) dr = -dr;
            if (dg < 0) dg = -dg;
            if (db < 0) db = -db;
            if (dr + dg + db > 30) cnt++;
        }
    }
    return cnt;
}

static void dt_render_readback_(LnvGpuDevice *dev, LnvRender2D *r2d, LnvUi *ui,
                                LnvGpuTexture rt, LnvGpuBuffer rb, uint32_t W, uint32_t H,
                                uint32_t pitch, int64_t time_ns, uint8_t *out_buf)
{
    LnvRender2DTarget rtt;
    LnvCanvas *cv = NULL;
    LnvGpuCommandBuffer *cb = NULL;
    LnvGpuTextureRegion reg;
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rtt, 0, sizeof(rtt));
    rtt.size = (uint32_t)sizeof(rtt);
    rtt.texture = rt;
    rtt.load = LNV_GPU_LOAD_CLEAR;
    rtt.clear_color = lnv_color8(255u, 255u, 255u, 255u);
    rtt.content_scale = 1.0f;
    rtt.time_ns = time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rtt, &cv) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, cv));
    LNV_CHECK_OK(lnv_render2d_end(r2d, cv, NULL));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cb) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = W;
    reg.height = H;
    lnv_gpu_cmd_copy_texture_to_buffer(cb, rt, &reg, rb, 0u, pitch);
    LNV_REQUIRE(lnv_gpu_submit(dev, cb) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, out_buf, (uint64_t)pitch * H) == LNV_OK);
}

static void test_doc_tabs_dock_space_panel_icon_and_narrow_hide(void)
{
    /* 1. Old LnvDockPanelDesc size compat, validation, OOM rollback, and Ctrl+Tab switcher icon. */
    {
        DtFx_ f;
        LnvNode dock = {0u}, p1 = {0u}, p2 = {0u};
        LnvDockPanelDesc pd;
        char long_icon[LNV_UI_MAX_ICON_NAME_BYTES + 2u];
        LNV_REQUIRE(dt_fx_init_ex_(&f, LNV_BUILTIN_THEME_LIGHT, false));

        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_WIDTH, lnv_length_dp(480.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(240.0f)));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), dock));

        /* Old desc size without icon_name succeeds cleanly. */
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
        pd = lnv_dock_panel_desc_default();
        pd.size = (uint32_t)offsetof(LnvDockPanelDesc, icon_name);
        pd.panel_id = "old_sz";
        pd.title_utf8 = "Old";
        pd.content = p1;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));

        /* Full desc with icon_name + invalid icon_name rejects without taking content ownership. */
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
        memset(long_icon, 'a', sizeof(long_icon) - 1u);
        long_icon[sizeof(long_icon) - 1u] = '\0';
        pd = lnv_dock_panel_desc_default();
        pd.panel_id = "ic_p";
        pd.title_utf8 = "Iconic";
        pd.content = p2;
        pd.icon_name = long_icon;
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &pd, "old_sz", LNV_DOCK_DROP_CENTER, 0.5f),
                         LNV_ERR_LIMIT_EXCEEDED);
        pd.icon_name = "bad\x07icon";
        LNV_CHECK_EQ_INT(lnv_dock_space_add_panel(f.ui, dock, &pd, "old_sz", LNV_DOCK_DROP_CENTER, 0.5f),
                         LNV_ERR_INVALID_DATA);
        pd.icon_name = "code";
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, dock, &pd, "old_sz", LNV_DOCK_DROP_CENTER, 0.5f));

        /* set_panel_icon validation, unregistered acceptance, OOM rollback, and clear. */
        LNV_CHECK_EQ_INT(lnv_dock_space_set_panel_icon(f.ui, dock, "ic_p", long_icon), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_dock_space_set_panel_icon(f.ui, dock, "ic_p", "\xFF"), LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_INT(lnv_dock_space_set_panel_icon(f.ui, dock, "missing", "code"), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(lnv_dock_space_set_panel_icon(f.ui, dock, NULL, "code"), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_OK(lnv_dock_space_set_panel_icon(f.ui, dock, "ic_p", "unregistered.icon"));

        lnv_tracking_allocator_fail_after(&f.tracker, 0u);
        LNV_CHECK_EQ_INT(lnv_dock_space_set_panel_icon(f.ui, dock, "ic_p", "info"), LNV_ERR_OUT_OF_MEMORY);
        lnv_tracking_allocator_fail_after(&f.tracker, SIZE_MAX);

        LNV_CHECK_OK(lnv_dock_space_set_panel_icon(f.ui, dock, "ic_p", ""));
        LNV_CHECK_OK(lnv_dock_space_set_panel_icon(f.ui, dock, "ic_p", NULL));
        LNV_CHECK_OK(lnv_dock_space_set_panel_icon(f.ui, dock, "ic_p", "code"));

        dt_fx_fini_(&f);
    }

    /* 2. D3D11 software render pixel verification: LTR icon, unregistered blank+reserved, narrow hide, RTL icon. */
    {
        LnvContext *ctx = NULL;
        LnvTextEngine *te = NULL;
        LnvFontCollection *fc = NULL;
        uint8_t *ttf = NULL;
        size_t ttf_sz = 0u;
        LnvFontSource fsrc;
        LnvFontCollectionDesc fcd;
        LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
        LnvGpuDevice *dev = NULL;
        LnvRender2D *r2d = NULL;
        LnvTheme *th = NULL;
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        const uint32_t W = 480u, H = 64u;
        const uint32_t PITCH = (W * 4u + 255u) & ~255u;
        LnvGpuTextureDesc td;
        LnvGpuTexture rt = {0u};
        LnvGpuBufferDesc bd;
        LnvGpuBuffer rb = {0u};
        uint8_t *pixels = NULL;
        uint8_t bg[3];
        LnvNode dock = {0u}, p_reg = {0u}, p_unk = {0u}, p_none = {0u};
        LnvDockPanelDesc pd;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        gdd.backend = LNV_GPU_BACKEND_D3D11;
        gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
        if (lnv_gpu_device_create(ctx, &gdd, &dev) != LNV_OK) {
            lnv_context_destroy(ctx);
            return;
        }
        LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
        ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_sz);
        LNV_REQUIRE(ttf != NULL);
        memset(&fsrc, 0, sizeof(fsrc));
        fsrc.data = ttf;
        fsrc.data_size = ttf_sz;
        fcd = lnv_font_collection_desc_default();
        fcd.sources = &fsrc;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
        LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
        LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &th) == LNV_OK);
        ud.render2d = r2d;
        ud.text = te;
        ud.fonts = fc;
        ud.theme = th;
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(
            ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = W; td.height = H;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = (uint64_t)PITCH * H;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
        pixels = (uint8_t *)malloc((size_t)PITCH * H);
        LNV_REQUIRE(pixels != NULL);

        /* Three 160-DIP tabs side by side in a 480-DIP DockSpace: [0..160]=registered "code",
         * [160..320]=unregistered "ghost.icon", [320..480]=no icon. */
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, dock, LNV_PROP_WIDTH, lnv_length_dp(480.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(64.0f)));
        LNV_CHECK_OK(lnv_node_set_bool(ui, dock, LNV_PROP_ALLOW_CLOSE, false));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), dock));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p_reg) == LNV_OK);
        pd = lnv_dock_panel_desc_default();
        pd.panel_id = "t0"; pd.title_utf8 = "MMMM"; pd.content = p_reg; pd.icon_name = "code";
        LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p_unk) == LNV_OK);
        pd = lnv_dock_panel_desc_default();
        pd.panel_id = "t1"; pd.title_utf8 = "MMMM"; pd.content = p_unk; pd.icon_name = "ghost.icon";
        LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, "t0", LNV_DOCK_DROP_CENTER, 0.5f));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p_none) == LNV_OK);
        pd = lnv_dock_panel_desc_default();
        pd.panel_id = "t2"; pd.title_utf8 = "MMMM"; pd.content = p_none; pd.icon_name = NULL;
        LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, "t0", LNV_DOCK_DROP_CENTER, 0.5f));
        LNV_CHECK_OK(lnv_dock_space_activate_panel(ui, dock, "t0"));

        /* Render LTR wide tabs (each 160 DIP). */
        fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        dt_render_readback_(dev, r2d, ui, rt, rb, W, H, PITCH, fi.time_ns, pixels);
        /* Tab 0 (active, [0..160]): background at (150, 14); registered icon at [10..24] has ink. */
        bg[0] = pixels[14u * PITCH + 150u * 4u + 0u];
        bg[1] = pixels[14u * PITCH + 150u * 4u + 1u];
        bg[2] = pixels[14u * PITCH + 150u * 4u + 2u];
        LNV_CHECK(dt_count_diff_px_(pixels, PITCH, W, H, 10u, 7u, 24u, 21u, bg) >= 10u);
        /* Tab 1 (inactive, [160..320]): unregistered icon draws NOTHING in [170..185], reserves space so text starts >= 190. */
        bg[0] = pixels[14u * PITCH + 310u * 4u + 0u];
        bg[1] = pixels[14u * PITCH + 310u * 4u + 1u];
        bg[2] = pixels[14u * PITCH + 310u * 4u + 2u];
        LNV_CHECK_EQ_INT((int)dt_count_diff_px_(pixels, PITCH, W, H, 170u, 7u, 185u, 21u, bg), 0);
        LNV_CHECK(dt_count_diff_px_(pixels, PITCH, W, H, 190u, 6u, 240u, 22u, bg) >= 10u);
        /* Tab 2 (inactive, [320..480]): no icon -> text starts immediately at [330..346]. */
        LNV_CHECK(dt_count_diff_px_(pixels, PITCH, W, H, 330u, 6u, 346u, 22u, bg) >= 10u);

        /* Narrow tab check: shrink DockSpace to 180 DIP -> 3 tabs of 60 DIP each (60 - 20 = 40 < 14+6+24=44).
         * Icon must NOT be drawn and space must NOT be reserved: Tab 1 (unregistered icon) now draws text in [70..85]! */
        LNV_CHECK_OK(lnv_node_set_length(ui, dock, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
        fi.time_ns += 16 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        dt_render_readback_(dev, r2d, ui, rt, rb, W, H, PITCH, fi.time_ns, pixels);
        bg[0] = pixels[4u * PITCH + 65u * 4u + 0u];
        bg[1] = pixels[4u * PITCH + 65u * 4u + 1u];
        bg[2] = pixels[4u * PITCH + 65u * 4u + 2u];
        LNV_CHECK(dt_count_diff_px_(pixels, PITCH, W, H, 70u, 6u, 85u, 22u, bg) >= 10u);

        /* RTL wide tab check: restore 480 DIP + direction = rtl -> Tab 0 is rightmost [320..480],
         * its "code" icon sits on the right at [456..470]. */
        LNV_CHECK_OK(lnv_node_set_length(ui, dock, LNV_PROP_WIDTH, lnv_length_dp(480.0f)));
        LNV_CHECK_OK(lnv_node_set_enum(ui, dock, LNV_PROP_DIRECTION, 2u));
        LNV_CHECK_OK(lnv_dock_space_set_panel_title(ui, dock, "t0", "I"));
        fi.time_ns += 16 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        dt_render_readback_(dev, r2d, ui, rt, rb, W, H, PITCH, fi.time_ns, pixels);
        bg[0] = pixels[14u * PITCH + 330u * 4u + 0u];
        bg[1] = pixels[14u * PITCH + 330u * 4u + 1u];
        bg[2] = pixels[14u * PITCH + 330u * 4u + 2u];
        LNV_CHECK(dt_count_diff_px_(pixels, PITCH, W, H, 456u, 7u, 470u, 21u, bg) >= 10u);
        LNV_CHECK_EQ_INT((int)dt_count_diff_px_(pixels, PITCH, W, H, 330u, 7u, 344u, 21u, bg), 0);

        free(pixels);
        lnv_gpu_buffer_destroy(dev, rb);
        lnv_gpu_texture_destroy(dev, rt);
        lnv_ui_destroy(ui);
        lnv_theme_release(th);
        lnv_render2d_destroy(r2d);
        lnv_font_collection_release(fc);
        free(ttf);
        lnv_text_engine_destroy(te);
        lnv_gpu_device_destroy(dev);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

static void test_doc_tabs_workbench_desc_defaults(void)
{
    DtFx_ f;
    LnvMenuModelItem child = lnv_menu_model_item_default();
    LnvMenuModelItem top = lnv_menu_model_item_default();
    LnvMenuModel *mm = NULL;
    LnvToolBarItemDesc tbi = lnv_tool_bar_item_desc_default();
    LnvStatusSectionDesc sbs = lnv_status_section_desc_default();
    LnvNode col = {0u}, tb = {0u}, sb = {0u};
    LnvSemanticId kids[8];

    LNV_CHECK_EQ_INT((int)child.kind, (int)LNV_MENU_MODEL_COMMAND);
    LNV_CHECK(child.command_name == NULL && child.label_utf8 == NULL && child.flags == 0u &&
              child.reserved0 == 0u && child.reserved1 == 0u);
    LNV_CHECK_EQ_INT((int)tbi.kind, (int)LNV_TOOLBAR_ITEM_COMMAND);
    LNV_CHECK(tbi.command_name == NULL && tbi.custom_node.id == 0u && !tbi.hide_in_overflow &&
              tbi.flags == 0u && tbi.reserved0 == 0u && tbi.reserved1 == 0u);
    LNV_CHECK_EQ_INT((int)sbs.kind, (int)LNV_STATUS_SECTION_TEXT);
    LNV_CHECK_EQ_INT((int)sbs.align, (int)LNV_STATUS_ALIGN_START);
    LNV_CHECK(sbs.visible && !sbs.live_region && sbs.flags == 0u && sbs.reserved0 == 0u && sbs.reserved1 == 0u);

    LNV_REQUIRE(dt_fx_init_ex_(&f, LNV_BUILTIN_THEME_LIGHT, false));
    child.command_name = "demo.act";
    top.kind = LNV_MENU_MODEL_SUBMENU;
    top.label_utf8 = "&File";
    top.children = &child;
    top.child_count = 1u;
    LNV_CHECK_OK(lnv_menu_model_create(f.ctx, &top, 1u, &mm));
    lnv_menu_model_destroy(mm);

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_STATUS_BAR, &sb) == LNV_OK);
    tbi.command_name = "demo.act";
    LNV_CHECK_OK(lnv_tool_bar_set_items(f.ui, tb, &tbi, 1u));
    sbs.section_id = "s0";
    sbs.text_utf8 = "Ready";
    /* Note: visible NOT manually set — relies on lnv_status_section_desc_default().visible == true. */
    LNV_CHECK_OK(lnv_status_bar_set_sections(f.ui, sb, &sbs, 1u));
    LNV_CHECK_OK(lnv_node_append(f.ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(f.ui, col, sb));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), col));
    dt_step_(&f, 400.0f, 120.0f, 16);
    LNV_CHECK(lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(sb), kids, 8u) >= 1u);

    dt_fx_fini_(&f);
}

LNV_TEST_SUITE(ui_doc_tabs) = {
    {"ui.doc_tabs.tab_view_pinned_order_and_close_suppression", test_doc_tabs_tab_view_pinned_order_and_close_suppression},
    {"ui.doc_tabs.tab_view_pinned_reorder_groups", test_doc_tabs_tab_view_pinned_reorder_groups},
    {"ui.doc_tabs.tab_view_dirty_layout_hover_a11y_and_hc", test_doc_tabs_tab_view_dirty_layout_hover_a11y_and_hc},
    {"ui.doc_tabs.dock_space_pinned_dirty_compat_and_json", test_doc_tabs_dock_space_pinned_dirty_compat_and_json},
    {"ui.doc_tabs.tab_view_mru_switcher_core_and_edges", test_doc_tabs_tab_view_mru_switcher_core_and_edges},
    {"ui.doc_tabs.switcher_mid_session_hazards", test_doc_tabs_switcher_mid_session_hazards},
    {"ui.doc_tabs.dock_space_mru_default_and_floating", test_doc_tabs_dock_space_mru_default_and_floating},
    {"ui.doc_tabs.tab_view_two_way_bindings", test_doc_tabs_tab_view_two_way_bindings},
    {"ui.doc_tabs.tab_view_randomized_oracle", test_doc_tabs_tab_view_randomized_oracle},
    {"ui.doc_tabs.switcher_announcement", test_doc_tabs_switcher_announcement},
    {"ui.doc_tabs.oom_sweep", test_doc_tabs_oom_sweep},
    {"ui.doc_tabs.dock_space_title_and_floating_sync", test_doc_tabs_dock_space_title_and_floating_sync},
    {"ui.doc_tabs.dock_space_panel_icon_and_narrow_hide", test_doc_tabs_dock_space_panel_icon_and_narrow_hide},
    {"ui.doc_tabs.workbench_desc_defaults", test_doc_tabs_workbench_desc_defaults},
};
LNV_TEST_SUITE_COUNT(ui_doc_tabs);
