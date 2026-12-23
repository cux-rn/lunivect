/*
 * Lunivect UI Workbench PR 2 unit tests: LnvMenuModel & in-window MenuBar (RFC-0028 §2, §11; T5-WB-02).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "../unit/test_synth_font.h"
#include "lunivect/ui_workbench.h"
#include "ui_internal.h"
#include "ui_menu_model_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Wb2Env_ {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvUi *ui;
} Wb2Env_;

static bool wb2_env_init_(Wb2Env_ *e)
{
    LnvContextDesc cd;
    LnvUiDesc ud;
    memset(e, 0, sizeof(*e));
    if (lnv_tracking_allocator_init(&e->tr, NULL) != LNV_OK) return false;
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
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(
        e->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    return true;
}

static void wb2_env_destroy_(Wb2Env_ *e)
{
    LnvAllocStats st;
    if (e->ui != NULL) lnv_ui_destroy(e->ui);
    if (e->ctx != NULL) lnv_context_destroy(e->ctx);
    lnv_tracking_allocator_stats(&e->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&e->tr);
}

static void wb2_pump_(LnvUi *ui, int64_t ts_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.time_ns = ts_ns;
    fi.width = 800.0f;
    fi.height = 600.0f;
    fi.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void wb2_key_ev_(LnvUi *ui, LnvEventType type, LnvKey key, LnvKeyMods mods, uint32_t sc, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = ts;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    ev.u.key.scancode = sc;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void wb2_ptr_(LnvUi *ui, LnvEventType type, float x, float y, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = ts;
    ev.u.pointer.pointer_id = 0u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

typedef struct Wb2ObsRec_ {
    uint32_t updates;
    uint32_t destroys;
} Wb2ObsRec_;

static void wb2_obs_fn_(const LnvMenuModel *model, bool destroyed, void *user)
{
    Wb2ObsRec_ *r = (Wb2ObsRec_ *)user;
    LNV_UNUSED(model);
    if (destroyed) r->destroys++;
    else r->updates++;
}

static void wb2_noop_cmd_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    if (user != NULL) (*(uint32_t *)user)++;
}

/* ==== 1. LnvMenuModel validation, atomicity & observer teardown (MM-01..03) ================== */

static void test_mm_validation_and_observers(void)
{
    Wb2Env_ e;
    LnvMenuModel *m = NULL;
    LnvMenuModelItem bad, child, top, dup_svc[2];
    LnvMenuModelObsId_ oid = 0u;
    Wb2ObsRec_ orec;
    uint32_t count = 0u;

    LNV_CHECK(wb2_env_init_(&e));
    memset(&orec, 0, sizeof(orec));

    /* Top-level must be SUBMENU. */
    memset(&bad, 0, sizeof(bad));
    bad.kind = LNV_MENU_MODEL_COMMAND;
    bad.command_name = "file.open";
    LNV_CHECK_EQ_INT(lnv_menu_model_create(e.ctx, &bad, 1u, &m), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(m == NULL);

    /* Non-zero flags/reserved rejected. */
    memset(&bad, 0, sizeof(bad));
    bad.kind = LNV_MENU_MODEL_SUBMENU;
    bad.label_utf8 = "File";
    bad.flags = 1u;
    LNV_CHECK_EQ_INT(lnv_menu_model_create(e.ctx, &bad, 1u, &m), LNV_ERR_INVALID_ARGUMENT);

    /* SERVICES on COMMAND rejected. */
    memset(&child, 0, sizeof(child));
    child.kind = LNV_MENU_MODEL_COMMAND;
    child.role = 16u; /* SERVICES */
    memset(&top, 0, sizeof(top));
    top.kind = LNV_MENU_MODEL_SUBMENU;
    top.label_utf8 = "App";
    top.children = &child;
    top.child_count = 1u;
    LNV_CHECK_EQ_INT(lnv_menu_model_create(e.ctx, &top, 1u, &m), LNV_ERR_INVALID_ARGUMENT);

    /* TOGGLE_FULLSCREEN on SUBMENU rejected. */
    memset(&bad, 0, sizeof(bad));
    bad.kind = LNV_MENU_MODEL_SUBMENU;
    bad.label_utf8 = "FS";
    bad.role = 19u;
    LNV_CHECK_EQ_INT(lnv_menu_model_create(e.ctx, &bad, 1u, &m), LNV_ERR_INVALID_ARGUMENT);

    /* Duplicate SERVICES rejected. */
    memset(dup_svc, 0, sizeof(dup_svc));
    dup_svc[0].kind = LNV_MENU_MODEL_SUBMENU; dup_svc[0].label_utf8 = "S1"; dup_svc[0].role = 16u;
    dup_svc[1].kind = LNV_MENU_MODEL_SUBMENU; dup_svc[1].label_utf8 = "S2"; dup_svc[1].role = 16u;
    LNV_CHECK_EQ_INT(lnv_menu_model_create(e.ctx, dup_svc, 2u, &m), LNV_ERR_INVALID_ARGUMENT);

    /* Depth > 8 rejected. */
    {
        LnvMenuModelItem chain[10];
        int d;
        memset(chain, 0, sizeof(chain));
        for (d = 9; d >= 0; --d) {
            chain[d].kind = LNV_MENU_MODEL_SUBMENU;
            chain[d].label_utf8 = "Sub";
            if (d < 9) {
                chain[d].children = &chain[d + 1];
                chain[d].child_count = 1u;
            }
        }
        LNV_CHECK_EQ_INT(lnv_menu_model_create(e.ctx, &chain[0], 1u, &m), LNV_ERR_LIMIT_EXCEEDED);
    }

    /* > 32 top menus rejected. */
    {
        LnvMenuModelItem tops[LNV_MENU_MODEL_MAX_TOP_MENUS + 1u];
        uint32_t i;
        memset(tops, 0, sizeof(tops));
        for (i = 0u; i <= LNV_MENU_MODEL_MAX_TOP_MENUS; ++i) {
            tops[i].kind = LNV_MENU_MODEL_SUBMENU;
            tops[i].label_utf8 = "M";
        }
        LNV_CHECK_EQ_INT(lnv_menu_model_create(e.ctx, tops, LNV_MENU_MODEL_MAX_TOP_MENUS + 1u, &m),
                         LNV_ERR_LIMIT_EXCEEDED);
    }

    /* Valid model + observer notify + atomic failure preserving old tree + auto-unbind on destroy. */
    memset(&child, 0, sizeof(child));
    child.kind = LNV_MENU_MODEL_COMMAND;
    child.command_name = "file.open";
    memset(&top, 0, sizeof(top));
    top.kind = LNV_MENU_MODEL_SUBMENU;
    top.label_utf8 = "&File";
    top.children = &child;
    top.child_count = 1u;
    LNV_CHECK_OK(lnv_menu_model_create(e.ctx, &top, 1u, &m));
    LNV_CHECK(m != NULL);
    LNV_CHECK_OK(lnv_menu_model_subscribe_(m, wb2_obs_fn_, &orec, &oid));

    /* Failed set_items must preserve previous content and NOT notify observers. */
    bad.kind = LNV_MENU_MODEL_SEPARATOR;
    LNV_CHECK_EQ_INT(lnv_menu_model_set_items(m, &bad, 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(orec.updates, 0u);
    LNV_CHECK(lnv_menu_model_top_menus_(m, &count) != NULL && count == 1u);

    /* Valid set_items updates and notifies. */
    top.label_utf8 = "&Edit";
    LNV_CHECK_OK(lnv_menu_model_set_items(m, &top, 1u));
    LNV_CHECK_EQ_U64(orec.updates, 1u);

    /* Destroy notifies observer with destroyed=true (NULL-safe too). */
    lnv_menu_model_destroy(m);
    lnv_menu_model_destroy(NULL);
    LNV_CHECK_EQ_U64(orec.destroys, 1u);

    wb2_env_destroy_(&e);
}

/* ==== 2. MenuBar focus, AltGr protection, mnemonics, edit roles, semantics (MB-01..11) ======= */

typedef struct Wb2ExecCtx_ {
    LnvUi *ui;
    uint32_t count;
    LnvNode focus_in_cb;
    LnvNode destroy_target;
} Wb2ExecCtx_;

static void wb2_exec_rec_(LnvUi *ui, LnvCommand cmd, void *user)
{
    Wb2ExecCtx_ *c = (Wb2ExecCtx_ *)user;
    LNV_UNUSED(cmd);
    c->count++;
    c->focus_in_cb = lnv_ui_focused(ui);
    if (c->destroy_target.id != 0u) {
        LnvNode t = c->destroy_target;
        c->destroy_target.id = 0u;
        lnv_node_destroy(ui, t);
    }
}

static LnvNode wb2_top_popup_(const LnvUi *ui)
{
    if (ui->popups.count == 0u) return (LnvNode){0u};
    return LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, ui->popups.count - 1u)->content;
}

static void test_mb_focus_altgr_mnemonics_and_a11y(void)
{
    Wb2Env_ e;
    LnvNode mb = {0u}, tf = {0u};
    LnvMenuModel *m = NULL;
    LnvMenuModelItem file_items[5], edit_items[1], tops[2];
    LnvCommand c_save = {0u};
    LnvCommandDesc cd;
    Wb2ExecCtx_ ec;
    LnvSemanticInfo sinfo;
    LnvSemanticId kids[4];
    uint32_t kcount = 0u;
    int64_t ts = 1000 * LNV_NS_PER_MS;

    LNV_CHECK(wb2_env_init_(&e));
    memset(&ec, 0, sizeof(ec));
    ec.ui = e.ui;

    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_MENU_BAR, &mb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &tf));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), mb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tf));

    cd = lnv_command_desc_default();
    cd.name = "file.save"; cd.label = "&Save"; cd.execute = wb2_exec_rec_; cd.user = &ec;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c_save));

    memset(file_items, 0, sizeof(file_items));
    file_items[0].kind = LNV_MENU_MODEL_SEPARATOR; /* leading sep: collapsed */
    file_items[1].kind = LNV_MENU_MODEL_COMMAND; file_items[1].role = 3u; /* macOS HIDE, NULL cmd: filtered */
    file_items[2].kind = LNV_MENU_MODEL_SEPARATOR; /* adjacent sep: collapsed */
    file_items[3].kind = LNV_MENU_MODEL_COMMAND; file_items[3].command_name = "file.save";
    file_items[4].kind = LNV_MENU_MODEL_SEPARATOR; /* trailing sep: collapsed */

    memset(edit_items, 0, sizeof(edit_items));
    edit_items[0].kind = LNV_MENU_MODEL_COMMAND; edit_items[0].role = 10u; /* COPY */

    memset(tops, 0, sizeof(tops));
    tops[0].kind = LNV_MENU_MODEL_SUBMENU; tops[0].label_utf8 = "&File";
    tops[0].children = file_items; tops[0].child_count = 5u;
    tops[1].kind = LNV_MENU_MODEL_SUBMENU; tops[1].label_utf8 = "&Edit && Tools";
    tops[1].children = edit_items; tops[1].child_count = 1u;

    LNV_CHECK_OK(lnv_menu_model_create(e.ctx, tops, 2u, &m));
    LNV_CHECK_OK(lnv_menu_bar_set_model(e.ui, mb, m));
    LNV_CHECK_OK(lnv_node_focus(e.ui, tf, LNV_FOCUS_PROGRAM));
    wb2_pump_(e.ui, ts);

    /* Semantics: LNV_ROLE_MENU_BAR + 2 virtual LNV_ROLE_MENU_ITEM children. */
    memset(&sinfo, 0, sizeof(sinfo));
    sinfo.size = (uint32_t)sizeof(sinfo);
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(mb), &sinfo));
    LNV_CHECK_EQ_U64(sinfo.base.role, LNV_ROLE_MENU_BAR);
    kcount = lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(mb), kids, 4u);
    LNV_CHECK_EQ_U64(kcount, 2u);
    memset(&sinfo, 0, sizeof(sinfo));
    sinfo.size = (uint32_t)sizeof(sinfo);
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[1], &sinfo));
    LNV_CHECK_EQ_U64(sinfo.base.role, LNV_ROLE_MENU_ITEM);
    LNV_CHECK(strcmp(sinfo.base.name, "Edit & Tools") == 0); /* && escaped to literal & */

    /* AltGr (RALT) sole press MUST NOT activate MenuBar! */
    wb2_key_ev_(e.ui, LNV_EVENT_KEY_DOWN, LNV_KEY_UNKNOWN, LNV_MOD_ALT | LNV_MOD_CTRL, LNV_SCANCODE_RALT, ts + 5 * LNV_NS_PER_MS);
    wb2_key_ev_(e.ui, LNV_EVENT_KEY_UP, LNV_KEY_UNKNOWN, 0u, LNV_SCANCODE_RALT, ts + 10 * LNV_NS_PER_MS);
    wb2_pump_(e.ui, ts + 15 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, tf.id);

    /* Ctrl+Alt+F (AltGr+F) MUST NOT trigger &File mnemonic! */
    wb2_key_ev_(e.ui, LNV_EVENT_KEY_DOWN, (LnvKey)'f', LNV_MOD_ALT | LNV_MOD_CTRL, 0u, ts + 20 * LNV_NS_PER_MS);
    wb2_pump_(e.ui, ts + 25 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, tf.id);

    /* Left Alt sole press activates MenuBar (captures previous_focus=tf); Escape restores tf. */
    wb2_key_ev_(e.ui, LNV_EVENT_KEY_DOWN, LNV_KEY_UNKNOWN, LNV_MOD_ALT, LNV_SCANCODE_LALT, ts + 30 * LNV_NS_PER_MS);
    wb2_key_ev_(e.ui, LNV_EVENT_KEY_UP, LNV_KEY_UNKNOWN, 0u, LNV_SCANCODE_LALT, ts + 35 * LNV_NS_PER_MS);
    wb2_pump_(e.ui, ts + 40 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, mb.id);
    wb2_key_ev_(e.ui, LNV_EVENT_KEY_DOWN, LNV_KEY_ESCAPE, 0u, 0u, ts + 45 * LNV_NS_PER_MS);
    wb2_pump_(e.ui, ts + 50 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, tf.id);

    /* F10 activates MenuBar; semantic EXPAND expands File submenu; mutate model while open closes cleanly. */
    wb2_key_ev_(e.ui, LNV_EVENT_KEY_DOWN, LNV_KEY_FROM_SCANCODE(67u), 0u, 0u, ts + 60 * LNV_NS_PER_MS);
    wb2_pump_(e.ui, ts + 65 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, mb.id);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(e.ui, kids[0], LNV_SEM_ACTION_EXPAND, NULL));
    wb2_pump_(e.ui, ts + 70 * LNV_NS_PER_MS);
    memset(&sinfo, 0, sizeof(sinfo));
    sinfo.size = (uint32_t)sizeof(sinfo);
    LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, kids[0], &sinfo));
    LNV_CHECK((sinfo.base.states & LNV_SEM_STATE_EXPANDED) != 0u);

    /* Mutating model while open closes dropdown cleanly without dangling. */
    LNV_CHECK_OK(lnv_menu_model_set_items(m, tops, 1u));
    wb2_pump_(e.ui, ts + 75 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(mb), kids, 4u), 1u);

    /* Destroying model BEFORE MenuBar auto-unbinds cleanly! */
    lnv_menu_model_destroy(m);
    wb2_pump_(e.ui, ts + 80 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(mb), kids, 4u), 0u);

    /* Edit role COPY routes to previous_focus TextField without double-dispatching command_name. */
    {
        LnvMenuModel *em = NULL;
        LnvMenuModelItem eitem, etop;
        LnvCommand c_copy = {0u};
        LnvCommandDesc ccd;
        uint32_t copy_cmd_hits = 0u;
        LnvSemanticId ekids[2];
        LnvUiNode_ *mbn;
        ccd = lnv_command_desc_default();
        ccd.name = "edit.copy"; ccd.label = "Copy"; ccd.execute = wb2_noop_cmd_; ccd.user = &copy_cmd_hits;
        LNV_CHECK_OK(lnv_ui_command_create(e.ui, &ccd, &c_copy));
        memset(&eitem, 0, sizeof(eitem));
        eitem.kind = LNV_MENU_MODEL_COMMAND;
        eitem.role = 10u; /* COPY */
        eitem.command_name = "edit.copy";
        memset(&etop, 0, sizeof(etop));
        etop.kind = LNV_MENU_MODEL_SUBMENU;
        etop.label_utf8 = "&Edit";
        etop.children = &eitem;
        etop.child_count = 1u;
        LNV_CHECK_OK(lnv_menu_model_create(e.ctx, &etop, 1u, &em));
        LNV_CHECK_OK(lnv_menu_bar_set_model(e.ui, mb, em));
        LNV_CHECK_OK(lnv_node_set_string(e.ui, tf, LNV_PROP_TEXT, "hello"));
        LNV_CHECK_OK(lnv_node_focus(e.ui, tf, LNV_FOCUS_PROGRAM));
        wb2_key_ev_(e.ui, LNV_EVENT_KEY_DOWN, (LnvKey)'a', LNV_MOD_PRIMARY, 0u, ts + 89 * LNV_NS_PER_MS);
        wb2_pump_(e.ui, ts + 90 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(mb), ekids, 2u), 1u);
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(e.ui, ekids[0], LNV_SEM_ACTION_EXPAND, NULL));
        wb2_pump_(e.ui, ts + 95 * LNV_NS_PER_MS);
        /* Trigger CLICK on first MenuItem inside open dropdown. */
        mbn = lnv_ui_get_node_(e.ui, mb);
        LNV_CHECK(mbn != NULL && mbn->widget_state != NULL);
        {
            LnvNode open_m = wb2_top_popup_(e.ui);
            LnvNode mi = (open_m.id != 0u) ? lnv_node_first_child(e.ui, open_m) : (LnvNode){0u};
            LNV_CHECK(mi.id != 0u);
            LNV_CHECK_OK(lnv_ui_semantic_action_ex(e.ui, lnv_semantic_id_node(mi), LNV_SEM_ACTION_CLICK, NULL));
        }
        wb2_pump_(e.ui, ts + 100 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, tf.id);
        LNV_CHECK_EQ_U64(copy_cmd_hits, 0u); /* TextField handled COPY, no double dispatch */

        /* Destroying MenuBar inside command callback must not crash or leak. */
        ec.destroy_target = mb;
        ec.count = 0u;
        eitem.role = 0u;
        eitem.command_name = "file.save";
        LNV_CHECK_OK(lnv_menu_model_set_items(em, &etop, 1u));
        wb2_pump_(e.ui, ts + 105 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(e.ui, lnv_semantic_id_node(mb), ekids, 2u), 1u);
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(e.ui, ekids[0], LNV_SEM_ACTION_EXPAND, NULL));
        wb2_pump_(e.ui, ts + 110 * LNV_NS_PER_MS);
        {
            LnvNode open_m = wb2_top_popup_(e.ui);
            LnvNode mi = (open_m.id != 0u) ? lnv_node_first_child(e.ui, open_m) : (LnvNode){0u};
            LNV_CHECK(mi.id != 0u);
            LNV_CHECK_OK(lnv_ui_semantic_action_ex(e.ui, lnv_semantic_id_node(mi), LNV_SEM_ACTION_CLICK, NULL));
        }
        wb2_pump_(e.ui, ts + 115 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(ec.count, 1u);
        LNV_CHECK(lnv_ui_get_node_(e.ui, mb) == NULL);
        lnv_menu_model_destroy(em);
    }

    wb2_env_destroy_(&e);
}

/* ==== 3. Randomized MenuBar invariants (MB-12) =============================================== */

static void test_mb_randomized_invariants(void)
{
    Wb2Env_ e;
    LnvNode mb = {0u}, tf = {0u};
    LnvMenuModel *m = NULL;
    LnvMenuModelItem items[2], tops[3];
    LnvCommand c = {0u};
    LnvCommandDesc cd;
    uint32_t hits = 0u, step;
    uint64_t rng = 0x51A7BEEF12345678ULL;
    int64_t ts = 2000 * LNV_NS_PER_MS;

    LNV_CHECK(wb2_env_init_(&e));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_MENU_BAR, &mb));
    LNV_CHECK_OK(lnv_node_create(e.ui, LNV_WIDGET_TEXT_FIELD, &tf));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), mb));
    LNV_CHECK_OK(lnv_node_append(e.ui, lnv_ui_root(e.ui), tf));
    cd = lnv_command_desc_default();
    cd.name = "t.go"; cd.label = "Go"; cd.execute = wb2_noop_cmd_; cd.user = &hits;
    LNV_CHECK_OK(lnv_ui_command_create(e.ui, &cd, &c));

    memset(items, 0, sizeof(items));
    items[0].kind = LNV_MENU_MODEL_COMMAND; items[0].command_name = "t.go";
    items[1].kind = LNV_MENU_MODEL_SEPARATOR;
    memset(tops, 0, sizeof(tops));
    tops[0].kind = LNV_MENU_MODEL_SUBMENU; tops[0].label_utf8 = "&File"; tops[0].children = items; tops[0].child_count = 2u;
    tops[1].kind = LNV_MENU_MODEL_SUBMENU; tops[1].label_utf8 = "&Edit"; tops[1].children = items; tops[1].child_count = 1u;
    tops[2].kind = LNV_MENU_MODEL_SUBMENU; tops[2].label_utf8 = "&View"; tops[2].children = items; tops[2].child_count = 1u;
    LNV_CHECK_OK(lnv_menu_model_create(e.ctx, tops, 3u, &m));
    LNV_CHECK_OK(lnv_menu_bar_set_model(e.ui, mb, m));

    for (step = 0u; step < 300u; ++step) {
        uint32_t op;
        rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
        op = (uint32_t)(rng % 7u);
        ts += 5 * LNV_NS_PER_MS;
        if (op == 0u) wb2_key_ev_(e.ui, LNV_EVENT_KEY_DOWN, LNV_KEY_FROM_SCANCODE(67u), 0u, 0u, ts);
        else if (op == 1u) wb2_key_ev_(e.ui, LNV_EVENT_KEY_DOWN, LNV_KEY_LEFT, 0u, 0u, ts);
        else if (op == 2u) wb2_key_ev_(e.ui, LNV_EVENT_KEY_DOWN, LNV_KEY_RIGHT, 0u, 0u, ts);
        else if (op == 3u) wb2_key_ev_(e.ui, LNV_EVENT_KEY_DOWN, LNV_KEY_ESCAPE, 0u, 0u, ts);
        else if (op == 4u) wb2_ptr_(e.ui, LNV_EVENT_POINTER_DOWN, (float)(rng % 180u), 12.0f, ts);
        else if (op == 5u) wb2_ptr_(e.ui, LNV_EVENT_POINTER_MOVE, (float)(rng % 200u), 12.0f, ts);
        else if (m != NULL) (void)lnv_menu_model_set_items(m, tops, 1u + (uint32_t)(rng % 3u));
        wb2_pump_(e.ui, ts);
        LNV_CHECK_EQ_U64(e.ui->callback_depth, 0u);
    }

    lnv_menu_model_destroy(m);
    wb2_env_destroy_(&e);
}

/* ==== 4. Font-loaded MenuBar snapshots & pixel assertions (MB-13) ============================ */

static void test_mb_snapshots_and_pixels(void)
{
    Wb2Env_ e;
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
    LnvNode col = {0u}, mb = {0u};
    LnvMenuModel *m = NULL;
    LnvMenuModelItem fitems[2], tops[3];
    LnvCommand c = {0u};
    LnvCommandDesc cd;
    uint32_t hits = 0u;
    static const struct {
        LnvBuiltinTheme theme;
        uint32_t dir;
        float scale;
        bool open_drop;
        float width;      /* 100: only File fits */
        uint32_t buttons;
    } k_cases[] = {
        {LNV_BUILTIN_THEME_DARK, 1u, 1.0f, true, 480.0f, 3u},
        {LNV_BUILTIN_THEME_LIGHT, 1u, 2.0f, false, 480.0f, 3u},
        {LNV_BUILTIN_THEME_DARK, 2u, 1.0f, false, 480.0f, 3u},
        {LNV_BUILTIN_THEME_DARK, 1u, 1.0f, false, 100.0f, 2u},
        {LNV_BUILTIN_THEME_LIGHT, 2u, 2.0f, false, 100.0f, 2u},
    };
    size_t ci;

    LNV_CHECK(wb2_env_init_(&e));
#if defined(__APPLE__)
    gdd.flags = 0u;
#else
    gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    if (lnv_gpu_device_create(e.ctx, &gdd, &dev) != LNV_OK || dev == NULL) {
        wb2_env_destroy_(&e);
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
        src.data = ttf; src.data_size = ttf_size;
        fcd.size = (uint32_t)sizeof(fcd); fcd.sources = &src; fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_CHECK_OK(lnv_font_collection_create(te, &fcd, &fc));
    }
    ud = lnv_ui_desc_default();
    ud.render2d = r2d; ud.text = te; ud.fonts = fc;
    LNV_CHECK_OK(lnv_ui_create(e.ctx, &ud, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));

    cd = lnv_command_desc_default();
    cd.execute = wb2_noop_cmd_; cd.user = &hits;
    cd.name = "file.open"; cd.label = "Open"; cd.shortcut.key = (LnvKey)'o'; cd.shortcut.mods = LNV_MOD_CTRL;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c));
    cd.name = "file.save"; cd.label = "Save"; cd.shortcut.key = (LnvKey)'s';
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c));

    memset(fitems, 0, sizeof(fitems));
    fitems[0].kind = LNV_MENU_MODEL_COMMAND; fitems[0].command_name = "file.open";
    fitems[1].kind = LNV_MENU_MODEL_COMMAND; fitems[1].command_name = "file.save";
    memset(tops, 0, sizeof(tops));
    tops[0].kind = LNV_MENU_MODEL_SUBMENU; tops[0].label_utf8 = "&File"; tops[0].children = fitems; tops[0].child_count = 2u;
    tops[1].kind = LNV_MENU_MODEL_SUBMENU; tops[1].label_utf8 = "&Edit";
    tops[2].kind = LNV_MENU_MODEL_SUBMENU; tops[2].label_utf8 = "&Help";
    LNV_CHECK_OK(lnv_menu_model_create(e.ctx, tops, 3u, &m));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_BAR, &mb));
    LNV_CHECK_OK(lnv_node_set_enum(ui, mb, LNV_PROP_SHOW_MNEMONICS, 1u)); /* always */
    LNV_CHECK_OK(lnv_menu_bar_set_model(ui, mb, m));
    LNV_CHECK_OK(lnv_node_append(ui, col, mb));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));

    for (ci = 0u; ci < sizeof(k_cases) / sizeof(k_cases[0]); ++ci) {
        uint32_t pw = (uint32_t)(k_cases[ci].width * k_cases[ci].scale);
        uint32_t ph = (uint32_t)(160.0f * k_cases[ci].scale);
        uint32_t pitch = ((pw * 4u + 255u) / 256u) * 256u;
        LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
        LnvGpuTexture rt = {0u};
        LnvGpuBufferDesc bd = lnv_gpu_buffer_desc_default();
        LnvGpuBuffer rb = {0u};
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvRender2DTarget tgt;
        LnvCanvas *canvas = NULL;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        LnvTheme *th = NULL;
        LnvColor8 clear_c = lnv_color8(128u, 0u, 128u, 255u);
        LnvSemanticId btns[4];
        uint8_t *raw_buf, *rgba;
        uint32_t y, i, diff = 0u;

        LNV_CHECK_OK(lnv_theme_create_builtin(e.ctx, k_cases[ci].theme, NULL, &th));
        LNV_CHECK_OK(lnv_ui_set_theme(ui, th));
        lnv_theme_release(th);
        LNV_CHECK_OK(lnv_node_set_enum(ui, mb, LNV_PROP_DIRECTION, k_cases[ci].dir));
        fi.width = k_cases[ci].width; fi.height = 160.0f; fi.content_scale = k_cases[ci].scale;
        fi.time_ns = (int64_t)(ci + 1u) * 100 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));

        if (k_cases[ci].open_drop) {
            LnvSemanticId kids[4];
            LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(mb), kids, 4u), 3u);
            LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, kids[0], LNV_SEM_ACTION_EXPAND, NULL));
            fi.time_ns += 16 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
        } else {
            LnvSemanticId kids[4];
            if (lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(mb), kids, 4u) >= 1u) {
                (void)lnv_ui_semantic_action_ex(ui, kids[0], LNV_SEM_ACTION_COLLAPSE, NULL);
                fi.time_ns += 16 * LNV_NS_PER_MS;
                LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(ui));
            }
        }

        td.width = pw; td.height = ph; td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &rt));
        bd.byte_size = (uint64_t)pitch * (uint64_t)ph;
        bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, NULL, &rb));

        memset(&tgt, 0, sizeof(tgt));
        tgt.size = (uint32_t)sizeof(tgt); tgt.texture = rt; tgt.content_scale = k_cases[ci].scale;
        tgt.load = LNV_GPU_LOAD_CLEAR; tgt.clear_color = clear_c;
        LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
        LNV_CHECK_OK(lnv_render2d_begin(r2d, &tgt, &canvas));
        LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));

        memset(&reg, 0, sizeof(reg));
        reg.width = pw; reg.height = ph;
        LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
        LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(dev, &cmd));
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, pitch);
        LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(dev));

        raw_buf = (uint8_t *)malloc((size_t)pitch * (size_t)ph);
        rgba = (uint8_t *)malloc((size_t)pw * (size_t)ph * 4u);
        LNV_CHECK(raw_buf != NULL && rgba != NULL);
        LNV_CHECK_OK(lnv_gpu_buffer_read(dev, rb, 0u, raw_buf, (size_t)pitch * (size_t)ph));
        for (y = 0u; y < ph; ++y) memcpy(rgba + (size_t)y * pw * 4u, raw_buf + (size_t)y * pitch, (size_t)pw * 4u);
        free(raw_buf);

        for (i = 0u; i < pw * ph; ++i) {
            if (rgba[i * 4u + 0u] != clear_c.r || rgba[i * 4u + 1u] != clear_c.g || rgba[i * 4u + 2u] != clear_c.b) {
                diff++;
            }
        }
        LNV_CHECK(diff > (pw * (uint32_t)(24.0f * k_cases[ci].scale)));
        /* Each button shows its label, and the one for the menus that do not fit its arrows. */
        LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(mb), btns, 4u), k_cases[ci].buttons);
        for (i = 0u; i < k_cases[ci].buttons; ++i) {
            LnvSemanticInfo si;
            uint32_t x0, y0, w, h, x, ink = 0u;
            memset(&si, 0, sizeof(si));
            si.size = (uint32_t)sizeof(si);
            LNV_CHECK_OK(lnv_ui_semantic_info(ui, btns[i], &si));
            x0 = (uint32_t)((si.bounds_dip.x + 4.0f) * k_cases[ci].scale);
            y0 = (uint32_t)((si.bounds_dip.y + 4.0f) * k_cases[ci].scale);
            w = (uint32_t)((si.bounds_dip.w - 8.0f) * k_cases[ci].scale);
            h = (uint32_t)((si.bounds_dip.h - 8.0f) * k_cases[ci].scale);
            LNV_CHECK(w > 0u && h > 0u && x0 + w <= pw && y0 + h <= ph);
            for (y = y0; y < y0 + h && y < ph; ++y) {
                for (x = x0; x < x0 + w && x < pw; ++x) {
                    if (memcmp(&rgba[((size_t)y * pw + x) * 4u], &rgba[((size_t)y0 * pw + x0) * 4u], 4u) != 0) ink++;
                }
            }
            LNV_CHECK(ink > (uint32_t)(10.0f * k_cases[ci].scale));
        }
        free(rgba);
        lnv_gpu_buffer_destroy(dev, rb);
        lnv_gpu_texture_destroy(dev, rt);
    }

    lnv_menu_model_destroy(m);
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(te);
    free(ttf);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    wb2_env_destroy_(&e);
}

LNV_TEST_SUITE(ui_workbench_p2) = {
    {"ui.workbench.menu_model_validation_and_observers", test_mm_validation_and_observers},
    {"ui.workbench.menubar_focus_altgr_mnemonics_and_a11y", test_mb_focus_altgr_mnemonics_and_a11y},
    {"ui.workbench.menubar_randomized_invariants", test_mb_randomized_invariants},
    {"ui.workbench.menubar_snapshots_and_pixels", test_mb_snapshots_and_pixels},
};
LNV_TEST_SUITE_COUNT(ui_workbench_p2);
