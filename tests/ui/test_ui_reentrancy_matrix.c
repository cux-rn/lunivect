/*
 * Lunivect UI - Built-in widget self-destroy reentrancy matrix test (PR E, T5-QA-02).
 *
 * Enumerates ALL concrete registered built-in widget classes via `ui->classes` and ALL registered
 * event types via `ui->events` so any future built-in widget or event is automatically covered.
 * Destroys the widget inside dispatched event callbacks (and widget model/source callbacks) while
 * verifying clean completion and zero leaks under LnvTrackingAllocator.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui_pickers.h"
#include "lunivect/ui_pro.h"
#include "ui_internal.h"

#include <string.h>

typedef struct MatrixDestroyCtx_ {
    LnvNode target;
    bool armed;
    bool fired;
} MatrixDestroyCtx_;

static void matrix_destroy_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    MatrixDestroyCtx_ *c = (MatrixDestroyCtx_ *)user;
    LNV_UNUSED(ev);
    if (c != NULL && c->armed && !c->fired && c->target.id != 0u) {
        c->fired = true;
        c->armed = false;
        lnv_node_destroy(ui, c->target);
    }
}

typedef struct MatrixListModel_ {
    LnvListModel base;
    LnvUi *ui;
    LnvNode target;
    uint32_t count;
    int destroy_in; /* 0=none, 1=subscribe, 2=unsubscribe */
    bool fired;
} MatrixListModel_;

static uint32_t mat_lm_count_(const LnvListModel *m) { return ((const MatrixListModel_ *)m)->count; }
static uint64_t mat_lm_key_(const LnvListModel *m, uint32_t i)
{
    LNV_UNUSED(m);
    return (uint64_t)(i + 1u);
}
static LnvResult mat_lm_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *u, uint64_t *out_tok)
{
    MatrixListModel_ *lm = (MatrixListModel_ *)m;
    LNV_UNUSED(fn); LNV_UNUSED(u);
    if (out_tok != NULL) *out_tok = 1ull;
    if (lm->destroy_in == 1 && !lm->fired) {
        lm->fired = true;
        lnv_node_destroy(lm->ui, lm->target);
    }
    return LNV_OK;
}
static void mat_lm_unsub_(LnvListModel *m, uint64_t tok)
{
    MatrixListModel_ *lm = (MatrixListModel_ *)m;
    LNV_UNUSED(tok);
    if (lm->destroy_in == 2 && !lm->fired) {
        lm->fired = true;
        lnv_node_destroy(lm->ui, lm->target);
    }
}
static const LnvListModelVtbl g_mat_lm_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl), mat_lm_count_, mat_lm_key_, NULL, NULL, mat_lm_sub_, mat_lm_unsub_
};

typedef struct MatrixTreeModel_ {
    LnvTreeModel base;
    LnvUi *ui;
    LnvNode target;
    int destroy_in; /* 0=none, 1=subscribe, 2=unsubscribe */
    bool fired;
} MatrixTreeModel_;

static uint32_t mat_tm_cc_(const LnvTreeModel *m, uint64_t parent_id)
{
    LNV_UNUSED(m);
    return parent_id == LNV_TREE_ROOT_ID ? 3u : 0u;
}
static uint64_t mat_tm_cid_(const LnvTreeModel *m, uint64_t parent_id, uint32_t index)
{
    LNV_UNUSED(m); LNV_UNUSED(parent_id);
    return (uint64_t)(index + 1u);
}
static bool mat_tm_hc_(const LnvTreeModel *m, uint64_t node_id)
{
    LNV_UNUSED(m); LNV_UNUSED(node_id);
    return false;
}
static LnvResult mat_tm_sub_(LnvTreeModel *m, LnvTreeModelChangedFn fn, void *u, uint64_t *out_tok)
{
    MatrixTreeModel_ *tm = (MatrixTreeModel_ *)m;
    LNV_UNUSED(fn); LNV_UNUSED(u);
    if (out_tok != NULL) *out_tok = 1ull;
    if (tm->destroy_in == 1 && !tm->fired) {
        tm->fired = true;
        lnv_node_destroy(tm->ui, tm->target);
    }
    return LNV_OK;
}
static void mat_tm_unsub_(LnvTreeModel *m, uint64_t tok)
{
    MatrixTreeModel_ *tm = (MatrixTreeModel_ *)m;
    LNV_UNUSED(tok);
    if (tm->destroy_in == 2 && !tm->fired) {
        tm->fired = true;
        lnv_node_destroy(tm->ui, tm->target);
    }
}
static const LnvTreeModelVtbl g_mat_tm_vtbl_ = {
    (uint32_t)sizeof(LnvTreeModelVtbl), mat_tm_cc_, mat_tm_cid_, mat_tm_hc_, NULL, mat_tm_sub_, mat_tm_unsub_
};

typedef struct MatrixPropSource_ {
    LnvPropertySource base;
    LnvUi *ui;
    LnvNode target;
    bool fired;
} MatrixPropSource_;

static MatrixPropSource_ *g_mat_ps_mut_ = NULL;

static uint32_t mat_ps_count_(const LnvPropertySource *s) { LNV_UNUSED(s); return 3u; }
static LnvResult mat_ps_desc_(const LnvPropertySource *s, uint32_t idx, LnvPropertyEntry *out)
{
    LNV_UNUSED(s);
    if (out == NULL || idx >= 3u) return LNV_ERR_INVALID_ARGUMENT;
    *out = lnv_property_entry_default();
    out->id = idx + 1u;
    out->group_utf8 = "G";
    out->name_utf8 = idx == 0u ? "p0" : (idx == 1u ? "p1" : "p2");
    out->type = LNV_VALUE_BOOL;
    if (idx == 1u && g_mat_ps_mut_ != NULL && !g_mat_ps_mut_->fired) {
        g_mat_ps_mut_->fired = true;
        lnv_node_destroy(g_mat_ps_mut_->ui, g_mat_ps_mut_->target);
    }
    return LNV_OK;
}
static LnvResult mat_ps_get_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    LNV_UNUSED(s); LNV_UNUSED(id);
    memset(out, 0, sizeof(*out));
    out->type = LNV_VALUE_BOOL;
    out->u.b = false;
    return LNV_OK;
}
static LnvResult mat_ps_set_(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{
    MatrixPropSource_ *ps = (MatrixPropSource_ *)s;
    LNV_UNUSED(id); LNV_UNUSED(v);
    if (!ps->fired) {
        ps->fired = true;
        lnv_node_destroy(ps->ui, ps->target);
    }
    return LNV_OK;
}
static const LnvPropertySourceVtbl g_mat_ps_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl), mat_ps_count_, mat_ps_desc_, mat_ps_get_, mat_ps_set_
};

static void matrix_attach_all_events_(LnvUi *ui, LnvNode node, MatrixDestroyCtx_ *ctx)
{
    size_t ei;
    for (ei = 0u; ei < ui->events.count; ++ei) {
        const LnvUiEventEntry_ *ee = (const LnvUiEventEntry_ *)ui->events.data + ei;
        if (ee->id == 0u) continue;
        (void)lnv_node_on(ui, node, ee->id, 0u, matrix_destroy_cb_, ctx, NULL);
    }
}

static void matrix_step_frame_(LnvUi *ui, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 480.0f;
    fi.height = 360.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void matrix_exercise_widget_mutators_(LnvUi *ui, LnvNode root, LnvWidgetClassId cid,
                                             const LnvUiEventEntry_ *events, size_t ev_count,
                                             int64_t *t_ns)
{
    uint32_t step;
    for (step = 0u; step < 6u; ++step) {
        LnvNode w = {0u};
        MatrixDestroyCtx_ dctx;
        LnvValue v;
        memset(&dctx, 0, sizeof(dctx));
        if (lnv_node_create(ui, cid, &w) != LNV_OK) return;
        (void)lnv_node_set_length(ui, w, LNV_PROP_WIDTH, lnv_length_dp(220.0f));
        (void)lnv_node_set_length(ui, w, LNV_PROP_HEIGHT, lnv_length_dp(120.0f));
        if (lnv_node_append(ui, root, w) != LNV_OK) {
            lnv_node_destroy(ui, w);
            return;
        }
        matrix_step_frame_(ui, *t_ns);
        *t_ns += 16000000LL;

        dctx.target = w;
        dctx.armed = true;
        dctx.fired = false;
        (void)events;
        (void)ev_count;
        matrix_attach_all_events_(ui, w, &dctx);

        if (step == 0u) {
            /* Focus gain / loss reentrancy */
            (void)lnv_node_focus(ui, w, LNV_FOCUS_TAB);
            if (lnv_node_is_valid(ui, w)) {
                (void)lnv_node_focus(ui, root, LNV_FOCUS_PROGRAM);
            }
        } else if (step == 1u) {
            /* Pointer down / up / wheel */
            LnvEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_DOWN;
            ev.u.pointer.button = LNV_BUTTON_LEFT;
            ev.u.pointer.x = 20.0f;
            ev.u.pointer.y = 20.0f;
            (void)lnv_ui_push_event(ui, &ev);
            matrix_step_frame_(ui, *t_ns);
            *t_ns += 16000000LL;
            if (lnv_node_is_valid(ui, w)) {
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_POINTER_UP;
                ev.u.pointer.button = LNV_BUTTON_LEFT;
                ev.u.pointer.x = 20.0f;
                ev.u.pointer.y = 20.0f;
                (void)lnv_ui_push_event(ui, &ev);
                matrix_step_frame_(ui, *t_ns);
                *t_ns += 16000000LL;
            }
        } else if (step == 2u) {
            /* Keyboard & text input */
            LnvEvent ev;
            (void)lnv_node_focus(ui, w, LNV_FOCUS_TAB);
            if (lnv_node_is_valid(ui, w)) {
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_KEY_DOWN;
                ev.u.key.key = LNV_KEY_RETURN;
                (void)lnv_ui_push_event(ui, &ev);
                matrix_step_frame_(ui, *t_ns);
                *t_ns += 16000000LL;
            }
            if (lnv_node_is_valid(ui, w)) {
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_TEXT_INPUT;
                ev.u.text.text = "x";
                (void)lnv_ui_push_event(ui, &ev);
                matrix_step_frame_(ui, *t_ns);
                *t_ns += 16000000LL;
            }
        } else if (step == 3u) {
            /* Semantic actions */
            LnvSemanticId sid = lnv_semantic_id_node(w);
            (void)lnv_ui_semantic_action_ex(ui, sid, LNV_SEM_ACTION_CLICK, NULL);
            if (lnv_node_is_valid(ui, w)) {
                memset(&v, 0, sizeof(v));
                v.type = LNV_VALUE_STRING;
                v.u.str.ptr = "abc";
                v.u.str.len = 3u;
                (void)lnv_ui_semantic_action_ex(ui, sid, LNV_SEM_ACTION_SET_VALUE, &v);
            }
            if (lnv_node_is_valid(ui, w)) {
                (void)lnv_ui_semantic_action_ex(ui, sid, LNV_SEM_ACTION_SELECT, NULL);
            }
        } else if (step == 4u) {
            /* Widget-specific public mutators (dispatched event destroys `w` at callback_depth == 0). */
            if (cid == LNV_WIDGET_TEXT_AREA) {
                (void)lnv_text_area_set_text(ui, w, "hello\nworld", 11u);
                if (lnv_node_is_valid(ui, w)) (void)lnv_text_area_scroll_to_line(ui, w, 1u);
            } else if (cid == LNV_WIDGET_COMBO_BOX) {
                static const char *const k_items[3] = {"A", "B", "C"};
                dctx.armed = false;
                (void)lnv_combo_box_set_items(ui, w, k_items, 3u);
                (void)lnv_node_set_int(ui, w, LNV_PROP_SELECTED_INDEX, 1);
                matrix_step_frame_(ui, *t_ns);
                *t_ns += 16000000LL;
                dctx.armed = true;
                (void)lnv_combo_box_set_items(ui, w, k_items, 1u);
            } else if (cid == LNV_WIDGET_TOAST) {
                LnvToastDesc td = lnv_toast_desc_default();
                uint64_t tid = 0u;
                (void)lnv_node_set_int(ui, w, LNV_PROP_MAX_VISIBLE, 1);
                td.message_utf8 = "m1";
                td.duration_ms = 0u;
                dctx.armed = false;
                (void)lnv_toast_host_push(ui, w, &td, &tid);
                dctx.armed = true;
                td.message_utf8 = "m2";
                (void)lnv_toast_host_push(ui, w, &td, NULL);
            } else if (cid == LNV_WIDGET_TREE_VIEW) {
                MatrixTreeModel_ tm;
                memset(&tm, 0, sizeof(tm));
                tm.base.vtbl = &g_mat_tm_vtbl_;
                tm.ui = ui;
                tm.target = w;
                dctx.armed = false;
                (void)lnv_tree_view_set_model(ui, w, &tm.base);
                dctx.armed = true;
                (void)lnv_tree_view_select_node(ui, w, 1ull, true);
                if (lnv_node_is_valid(ui, w)) (void)lnv_tree_view_set_model(ui, w, NULL);
            } else if (cid == LNV_WIDGET_TABLE_VIEW) {
                MatrixListModel_ lm;
                LnvTableColumnDesc col = lnv_table_column_desc_default();
                uint64_t ep = 0u;
                memset(&lm, 0, sizeof(lm));
                lm.base.vtbl = &g_mat_lm_vtbl_;
                lm.ui = ui;
                lm.target = w;
                lm.count = 4u;
                col.column_id = 1u;
                col.title_utf8 = "C";
                col.width_dip = 80.0f;
                dctx.armed = false;
                (void)lnv_table_view_set_columns(ui, w, &col, 1u);
                (void)lnv_table_view_set_model(ui, w, &lm.base);
                dctx.armed = true;
                (void)lnv_table_view_request_sort(ui, w, 1u, LNV_SORT_ASC, &ep);
                if (lnv_node_is_valid(ui, w)) (void)lnv_table_view_set_selected_row(ui, w, 0u, true);
                if (lnv_node_is_valid(ui, w)) (void)lnv_table_view_set_model(ui, w, NULL);
            } else if (cid == LNV_WIDGET_PROPERTY_GRID) {
                MatrixPropSource_ ps;
                LnvValue bv;
                memset(&ps, 0, sizeof(ps));
                ps.base.vtbl = &g_mat_ps_vtbl_;
                ps.ui = ui;
                ps.target = w;
                dctx.armed = false;
                g_mat_ps_mut_ = NULL;
                (void)lnv_property_grid_set_source(ui, w, &ps.base);
                dctx.armed = true;
                memset(&bv, 0, sizeof(bv));
                bv.type = LNV_VALUE_BOOL;
                bv.u.b = true;
                (void)lnv_property_grid_set_value(ui, w, 1u, &bv);
            } else if (cid == LNV_WIDGET_SPIN_BOX) {
                (void)lnv_spin_box_set_value(ui, w, 3.0);
            } else if (cid == LNV_WIDGET_RICH_TEXT) {
                LnvRichTextSpan sp;
                memset(&sp, 0, sizeof(sp));
                sp.text_utf8 = "link";
                sp.text_len = 4u;
                sp.link_id = 1u;
                (void)lnv_rich_text_set_spans(ui, w, &sp, 1u);
            } else if (cid == LNV_WIDGET_COLOR_PICKER) {
                /* The brightness, as a screen reader changes it (another hue leaves black as it is): onChange destroys `w`. */
                memset(&v, 0, sizeof(v));
                v.type = LNV_VALUE_FLOAT;
                v.u.f = 50.0f;
                (void)lnv_ui_semantic_action_ex(ui, lnv_semantic_id_virtual(w, 2u), LNV_SEM_ACTION_SET_VALUE, &v);
                LNV_CHECK(dctx.fired);
            } else if (cid == LNV_WIDGET_COLOR_WELL || cid == LNV_WIDGET_FONT_PICKER) {
                (void)lnv_node_set_bool(ui, w, LNV_PROP_OPEN, true);
                if (lnv_node_is_valid(ui, w)) (void)lnv_node_set_bool(ui, w, LNV_PROP_OPEN, false);
            }
        } else if (step == 5u) {
            /* Model/source callback self-destroy pass for widgets exposing external callbacks. */
            if (cid == LNV_WIDGET_PROPERTY_GRID) {
                MatrixPropSource_ ps;
                memset(&ps, 0, sizeof(ps));
                ps.base.vtbl = &g_mat_ps_vtbl_;
                ps.ui = ui;
                ps.target = w;
                dctx.armed = false;
                g_mat_ps_mut_ = &ps;
                (void)lnv_property_grid_set_source(ui, w, &ps.base);
                g_mat_ps_mut_ = NULL;
            } else if (cid == LNV_WIDGET_COMBO_BOX) {
                MatrixListModel_ lm;
                memset(&lm, 0, sizeof(lm));
                lm.base.vtbl = &g_mat_lm_vtbl_;
                lm.ui = ui;
                lm.target = w;
                lm.count = 3u;
                lm.destroy_in = 1;
                dctx.armed = false;
                (void)lnv_combo_box_set_model(ui, w, &lm.base, NULL, NULL);
                if (lnv_node_is_valid(ui, w)) (void)lnv_combo_box_set_model(ui, w, NULL, NULL, NULL);
            } else if (cid == LNV_WIDGET_TREE_VIEW) {
                MatrixTreeModel_ tm;
                memset(&tm, 0, sizeof(tm));
                tm.base.vtbl = &g_mat_tm_vtbl_;
                tm.ui = ui;
                tm.target = w;
                tm.destroy_in = 1;
                dctx.armed = false;
                (void)lnv_tree_view_set_model(ui, w, &tm.base);
                if (lnv_node_is_valid(ui, w)) (void)lnv_tree_view_set_model(ui, w, NULL);
            } else if (cid == LNV_WIDGET_TABLE_VIEW) {
                MatrixListModel_ lm;
                memset(&lm, 0, sizeof(lm));
                lm.base.vtbl = &g_mat_lm_vtbl_;
                lm.ui = ui;
                lm.target = w;
                lm.count = 3u;
                lm.destroy_in = 1;
                dctx.armed = false;
                (void)lnv_table_view_set_model(ui, w, &lm.base);
                if (lnv_node_is_valid(ui, w)) (void)lnv_table_view_set_model(ui, w, NULL);
            } else if (cid == LNV_WIDGET_LIST_VIEW) {
                MatrixListModel_ lm;
                memset(&lm, 0, sizeof(lm));
                lm.base.vtbl = &g_mat_lm_vtbl_;
                lm.ui = ui;
                lm.target = w;
                lm.count = 3u;
                lm.destroy_in = 1;
                dctx.armed = false;
                (void)lnv_list_view_set_model(ui, w, &lm.base);
                if (lnv_node_is_valid(ui, w)) (void)lnv_list_view_set_model(ui, w, NULL);
            }
        }

        if (lnv_node_is_valid(ui, w)) {
            if (cid == LNV_WIDGET_LIST_VIEW) (void)lnv_list_view_set_model(ui, w, NULL);
            if (cid == LNV_WIDGET_TREE_VIEW) (void)lnv_tree_view_set_model(ui, w, NULL);
            if (cid == LNV_WIDGET_TABLE_VIEW) (void)lnv_table_view_set_model(ui, w, NULL);
            if (cid == LNV_WIDGET_COMBO_BOX) (void)lnv_combo_box_set_model(ui, w, NULL, NULL, NULL);
            if (cid == LNV_WIDGET_PROPERTY_GRID) (void)lnv_property_grid_set_source(ui, w, NULL);
            lnv_node_destroy(ui, w);
        }
        matrix_step_frame_(ui, *t_ns);
        *t_ns += 16000000LL;
    }
}

static void test_ui_reentrancy_matrix_all_builtin_widgets(void)
{
    LnvTrackingAllocator ta;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root;
    size_t ci, class_count;
    uint32_t concrete_tested = 0u;
    int64_t t_ns = 16000000LL;

    LNV_REQUIRE(lnv_tracking_allocator_init(&ta, NULL) == LNV_OK);
    cd.allocator = &ta.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_color_well(ui) == LNV_OK);   /* with ColorPicker */
    LNV_REQUIRE(lnv_ui_register_widget_font_picker(ui) == LNV_OK);
    root = lnv_ui_root(ui);
    LNV_REQUIRE(root.id != 0u);

    class_count = ui->classes.count;
    LNV_CHECK(class_count > 30u);
    for (ci = 0u; ci < class_count; ++ci) {
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, (uint32_t)ci);
        if (cls->abstract_class) continue;
        concrete_tested++;
        matrix_exercise_widget_mutators_(ui, root, cls->id,
                                         (const LnvUiEventEntry_ *)ui->events.data,
                                         ui->events.count, &t_ns);
    }
    LNV_CHECK(concrete_tested >= 30u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&ta, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&ta);
}

LNV_TEST_SUITE(ui_reentrancy_matrix) = {
    {"ui.matrix.all_builtin_widgets_self_destroy", test_ui_reentrancy_matrix_all_builtin_widgets},
};
LNV_TEST_SUITE_COUNT(ui_reentrancy_matrix);
