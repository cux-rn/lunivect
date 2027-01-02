/*
 * Lunivect UI - Extended semantics, virtual children, built-in widget semantic metadata,
 * and incremental semantic event observer tests (T4-A11Y-01 PR 2, RFC-0017 §2-§3).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_workbench.h"
#include "ui_internal.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void semex_step(LnvUi *ui, float w, float h, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

typedef struct SemEvLog {
    uint32_t total;
    uint32_t batch_calls;
    uint32_t focus_cnt;
    uint32_t value_cnt;
    uint32_t state_cnt;
    uint32_t name_cnt;
    uint32_t struct_cnt;
    uint32_t text_sel_cnt;
    uint32_t live_cnt;
    uint32_t destroy_cnt;
    LnvSemanticId last_focus;
    LnvSemanticId last_value;
    LnvSemanticId last_struct;
    LnvSemanticId last_destroy;
    LnvLiveRegion last_live_pol;
    char last_announce[128];
} SemEvLog;

static void semex_observer(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    SemEvLog *log = (SemEvLog *)user;
    uint32_t i;
    (void)ui;
    log->batch_calls++;
    log->total += count;
    for (i = 0u; i < count; ++i) {
        const LnvSemanticEvent *e = &events[i];
        switch (e->kind) {
        case LNV_SEM_EVENT_FOCUS_CHANGED:
            log->focus_cnt++;
            log->last_focus = e->id;
            break;
        case LNV_SEM_EVENT_VALUE_CHANGED:
            log->value_cnt++;
            log->last_value = e->id;
            break;
        case LNV_SEM_EVENT_STATE_CHANGED:
            log->state_cnt++;
            break;
        case LNV_SEM_EVENT_NAME_CHANGED:
            log->name_cnt++;
            break;
        case LNV_SEM_EVENT_STRUCTURE_CHANGED:
            log->struct_cnt++;
            log->last_struct = e->id;
            break;
        case LNV_SEM_EVENT_TEXT_SEL_CHANGED:
            log->text_sel_cnt++;
            break;
        case LNV_SEM_EVENT_LIVE_REGION:
            log->live_cnt++;
            log->last_live_pol = e->live_region;
            if (e->announcement != NULL) {
                (void)snprintf(log->last_announce, sizeof(log->last_announce), "%s", e->announcement);
            }
            break;
        case LNV_SEM_EVENT_NODE_DESTROYED:
            log->destroy_cnt++;
            log->last_destroy = e->id;
            break;
        default:
            break;
        }
    }
}

/* ---- 1. SplitView Virtual Splitters (KI-050 regression, RFC-0017 §2.5) ---------------------- */

static void test_split_view_virtual_splitters(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, sv, p0, p1, p2;
    LnvSemanticId kids[8];
    uint32_t n_kids;
    LnvSemanticInfo info;
    SemEvLog log;
    LnvRect b0_before, b0_after;
    LnvValue v;
    int64_t t = 16000000LL;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK(lnv_semantic_id_equal(lnv_ui_semantic_root(ui), lnv_semantic_id_node(root)));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SPLIT_VIEW, &sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p0) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, p0, LNV_PROP_ACCESSIBLE_NAME, "Pane 0"));
    LNV_CHECK_OK(lnv_node_set_string(ui, p1, LNV_PROP_ACCESSIBLE_NAME, "Pane 1"));
    LNV_CHECK_OK(lnv_node_set_string(ui, p2, LNV_PROP_ACCESSIBLE_NAME, "Pane 2"));
    LNV_CHECK_OK(lnv_node_set_length(ui, p0, LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, p1, LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, p2, LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_WIDTH, lnv_length_dp(608.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, sv, p0));
    LNV_CHECK_OK(lnv_node_append(ui, sv, p1));
    LNV_CHECK_OK(lnv_node_append(ui, sv, p2));
    LNV_CHECK_OK(lnv_node_append(ui, root, sv));

    semex_step(ui, 800.0f, 400.0f, t);
    t += 16000000LL;

    /* SplitView exposes 3 panes followed by 2 virtual splitters (RFC-0017 §2.5). */
    n_kids = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(sv), kids, 8u);
    LNV_CHECK_EQ_U64(n_kids, 5u);
    LNV_CHECK(lnv_semantic_id_equal(kids[0], lnv_semantic_id_node(p0)));
    LNV_CHECK(lnv_semantic_id_equal(kids[1], lnv_semantic_id_node(p1)));
    LNV_CHECK(lnv_semantic_id_equal(kids[2], lnv_semantic_id_node(p2)));
    LNV_CHECK(lnv_semantic_id_equal(kids[3], lnv_semantic_id_virtual(sv, 1u)));
    LNV_CHECK(lnv_semantic_id_equal(kids[4], lnv_semantic_id_virtual(sv, 2u)));

    /* Parent of virtual splitter is SplitView. */
    LNV_CHECK(lnv_semantic_id_equal(lnv_ui_semantic_parent(ui, kids[3]), lnv_semantic_id_node(sv)));
    /* Virtual children are leaves. */
    LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(ui, kids[3], NULL, 0u), 0u);

    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, kids[3], &info));
    LNV_CHECK_EQ_U64(info.base.role, LNV_ROLE_SPLITTER);
    LNV_CHECK(info.base.name != NULL && strcmp(info.base.name, "Splitter 1") == 0);
    LNV_CHECK(info.bounds_dip.w >= 4.0f && info.bounds_dip.h >= 200.0f);
    LNV_CHECK_NEAR(info.base.value, 200.0f, 2.0f);
    LNV_CHECK_NEAR(info.step, 10.0f, 1e-3f);
    LNV_CHECK((info.flags & LNV_SEM_FLAG_HORIZONTAL) != 0u);
    LNV_CHECK((info.base.actions & (LNV_SEM_ACTION_FOCUS | LNV_SEM_ACTION_INCREMENT | LNV_SEM_ACTION_DECREMENT |
                                    LNV_SEM_ACTION_SET_VALUE)) ==
              (LNV_SEM_ACTION_FOCUS | LNV_SEM_ACTION_INCREMENT | LNV_SEM_ACTION_DECREMENT | LNV_SEM_ACTION_SET_VALUE));

    /* Out-of-range virtual sub_id returns NOT_FOUND. */
    {
        LnvSemanticInfo bad = lnv_semantic_info_init();
        LNV_CHECK_EQ_INT(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(sv, 99u), &bad), LNV_ERR_NOT_FOUND);
    }

    /* Hit-test at splitter 1 center returns virtual splitter 1. */
    {
        LnvVec2 pt = lnv_vec2(info.bounds_dip.x + info.bounds_dip.w * 0.5f,
                              info.bounds_dip.y + info.bounds_dip.h * 0.5f);
        LnvSemanticId hit = lnv_ui_semantic_hit_test(ui, pt);
        LNV_CHECK(lnv_semantic_id_equal(hit, kids[3]));
    }

    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, semex_observer, &log));

    /* FOCUS virtual splitter 2 -> semantic_focused returns {sv, 2}. */
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, kids[4], LNV_SEM_ACTION_FOCUS, NULL));
    semex_step(ui, 800.0f, 400.0f, t);
    t += 16000000LL;
    LNV_CHECK(lnv_semantic_id_equal(lnv_ui_semantic_focused(ui), kids[4]));
    LNV_CHECK(log.focus_cnt >= 1u);
    LNV_CHECK(lnv_semantic_id_equal(log.last_focus, kids[4]));

    /* INCREMENT / DECREMENT / SET_VALUE resize pane 0 and emit VALUE_CHANGED on splitter 1. */
    b0_before = lnv_node_window_bounds(ui, p0);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, kids[3], LNV_SEM_ACTION_INCREMENT, NULL));
    semex_step(ui, 800.0f, 400.0f, t);
    t += 16000000LL;
    b0_after = lnv_node_window_bounds(ui, p0);
    LNV_CHECK_NEAR(b0_after.w - b0_before.w, 10.0f, 2.0f);
    LNV_CHECK(log.value_cnt >= 1u);
    LNV_CHECK(lnv_semantic_id_equal(log.last_value, kids[3]));

    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, kids[3], LNV_SEM_ACTION_DECREMENT, NULL));
    semex_step(ui, 800.0f, 400.0f, t);
    t += 16000000LL;
    LNV_CHECK_NEAR(lnv_node_window_bounds(ui, p0).w, b0_before.w, 2.0f);

    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = 260.0f;
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, kids[3], LNV_SEM_ACTION_SET_VALUE, &v));
    semex_step(ui, 800.0f, 400.0f, t);
    LNV_CHECK_NEAR(lnv_node_window_bounds(ui, p0).w, 260.0f, 2.0f);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* ---- 2. TabView Virtual Tabs & TabPanel (RFC-0017 §2.5) ------------------------------------- */

static void test_tab_view_virtual_tabs(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, tv, p0, p1, p2;
    LnvSemanticId kids[8];
    uint32_t n_kids;
    LnvSemanticInfo info;
    int64_t t = 16000000LL;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p0) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set_string(ui, p0, LNV_PROP_TAB_VIEW_TITLE, "General"));
    LNV_CHECK_OK(lnv_node_set_string(ui, p1, LNV_PROP_TAB_VIEW_TITLE, "Locked"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, p1, LNV_PROP_TAB_VIEW_DISABLED, true));
    LNV_CHECK_OK(lnv_node_set_string(ui, p2, LNV_PROP_TAB_VIEW_TITLE, "Audio"));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_WIDTH, lnv_length_dp(500.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));

    LNV_CHECK_OK(lnv_node_append(ui, tv, p0));
    LNV_CHECK_OK(lnv_node_append(ui, tv, p1));
    LNV_CHECK_OK(lnv_node_append(ui, tv, p2));
    LNV_CHECK_OK(lnv_node_append(ui, root, tv));

    semex_step(ui, 600.0f, 400.0f, t);
    t += 16000000LL;

    /* Order: 3 virtual TAB headers first, then active TAB_PANEL p0. */
    n_kids = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(tv), kids, 8u);
    LNV_CHECK_EQ_U64(n_kids, 4u);
    LNV_CHECK(lnv_semantic_id_equal(kids[0], lnv_semantic_id_virtual(tv, 1u)));
    LNV_CHECK(lnv_semantic_id_equal(kids[1], lnv_semantic_id_virtual(tv, 2u)));
    LNV_CHECK(lnv_semantic_id_equal(kids[2], lnv_semantic_id_virtual(tv, 3u)));
    LNV_CHECK(lnv_semantic_id_equal(kids[3], lnv_semantic_id_node(p0)));

    /* Active panel role is TAB_PANEL. */
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, kids[3], &info));
    LNV_CHECK_EQ_U64(info.base.role, LNV_ROLE_TAB_PANEL);

    /* Tab 1 info: TAB, "General", 1 of 3, SELECTED, controls -> p0. */
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, kids[0], &info));
    LNV_CHECK_EQ_U64(info.base.role, LNV_ROLE_TAB);
    LNV_CHECK(info.base.name != NULL && strcmp(info.base.name, "General") == 0);
    LNV_CHECK_EQ_U64(info.set_size, 3u);
    LNV_CHECK_EQ_U64(info.pos_in_set, 1u);
    LNV_CHECK((info.base.states & LNV_SEM_STATE_SELECTED) != 0u);
    LNV_CHECK(lnv_semantic_id_equal(info.controls, lnv_semantic_id_node(p0)));
    LNV_CHECK(info.bounds_dip.w > 10.0f && info.bounds_dip.h > 10.0f);

    /* Disabled tab 2 rejects SELECT with PRECONDITION. */
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, kids[1], &info));
    LNV_CHECK((info.base.states & LNV_SEM_STATE_DISABLED) != 0u);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(ui, kids[1], LNV_SEM_ACTION_SELECT, NULL), LNV_ERR_PRECONDITION);

    /* Hit-test tab 3 center returns {tv, 3}. */
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, kids[2], &info));
    {
        LnvVec2 pt = lnv_vec2(info.bounds_dip.x + info.bounds_dip.w * 0.5f,
                              info.bounds_dip.y + info.bounds_dip.h * 0.5f);
        LNV_CHECK(lnv_semantic_id_equal(lnv_ui_semantic_hit_test(ui, pt), kids[2]));
    }

    /* SELECT + FOCUS on tab 3 switches active panel to p2 and focuses {tv, 3}. */
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, kids[2], LNV_SEM_ACTION_FOCUS, NULL));
    semex_step(ui, 600.0f, 400.0f, t);

    LNV_CHECK(lnv_semantic_id_equal(lnv_ui_semantic_focused(ui), kids[2]));
    n_kids = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(tv), kids, 8u);
    LNV_CHECK_EQ_U64(n_kids, 4u);
    LNV_CHECK(lnv_semantic_id_equal(kids[3], lnv_semantic_id_node(p2)));

    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, kids[2], &info));
    LNV_CHECK((info.base.states & (LNV_SEM_STATE_SELECTED | LNV_SEM_STATE_FOCUSED)) ==
              (LNV_SEM_STATE_SELECTED | LNV_SEM_STATE_FOCUSED));

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* ---- 3. ListView 1M Virtualized Rows: SetSize/PosInSet/Select/Deselect/Scroll --------------- */

typedef struct SemMillionModel {
    LnvListModel base;
    uint32_t count;
} SemMillionModel;

static uint32_t sm_count(const LnvListModel *m) { return ((const SemMillionModel *)m)->count; }
static LnvResult sm_sub(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *tok)
{
    (void)m;
    (void)fn;
    (void)user;
    *tok = 1u;
    return LNV_OK;
}
static void sm_unsub(LnvListModel *m, uint64_t tok)
{
    (void)m;
    (void)tok;
}

static LnvResult sm_create_item(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    (void)view_type;
    (void)user;
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out_node);
}

static void sm_bind_item(LnvUi *ui, LnvNode item, const LnvListModel *model, uint32_t index, void *user)
{
    char buf[32];
    (void)model;
    (void)user;
    (void)snprintf(buf, sizeof(buf), "Row %u", (unsigned)index);
    (void)lnv_node_set_string(ui, item, LNV_PROP_TEXT, buf);
}

static void test_list_view_scroll_and_rows(void)
{
    static const LnvListModelVtbl k_vtbl = {
        (uint32_t)sizeof(LnvListModelVtbl), sm_count, NULL, NULL, NULL, sm_sub, sm_unsub
    };
    SemMillionModel model;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, lv;
    LnvSemanticInfo info;
    LnvSemanticId kids[64];
    uint32_t n_kids;
    LnvValue pv;
    int64_t t = 16000000LL;

    model.base.vtbl = &k_vtbl;
    model.count = 1000000u;
    del.create_item = sm_create_item;
    del.bind_item = sm_bind_item;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 30.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, lv, LNV_PROP_SELECTION_MODE, 2u)); /* multiple */
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &model.base));
    LNV_CHECK_OK(lnv_node_append(ui, root, lv));

    semex_step(ui, 400.0f, 400.0f, t);
    t += 16000000LL;

    /* Container metadata: LIST, MULTISELECT, scrollable vertically, 0%. */
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(lv), &info));
    LNV_CHECK_EQ_U64(info.base.role, LNV_ROLE_LIST);
    LNV_CHECK((info.flags & (LNV_SEM_FLAG_MULTISELECT | LNV_SEM_FLAG_VERTICAL)) ==
              (LNV_SEM_FLAG_MULTISELECT | LNV_SEM_FLAG_VERTICAL));
    LNV_CHECK((info.base.actions & LNV_SEM_ACTION_SCROLL) != 0u);
    LNV_CHECK_NEAR(info.scroll_v_percent, 0.0f, 0.5f);
    LNV_CHECK(info.scroll_v_view_percent > 0.0f && info.scroll_v_view_percent < 1.0f);

    /* Only realized rows exposed (never 1M). */
    n_kids = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(lv), kids, 64u);
    LNV_CHECK(n_kids >= 10u && n_kids <= 64u);

    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, kids[0], &info));
    LNV_CHECK_EQ_U64(info.base.role, LNV_ROLE_LIST_ITEM);
    LNV_CHECK_EQ_U64(info.set_size, 1000000u);
    LNV_CHECK_EQ_U64(info.pos_in_set, 1u);
    LNV_CHECK((info.base.actions & (LNV_SEM_ACTION_SELECT | LNV_SEM_ACTION_DESELECT)) ==
              (LNV_SEM_ACTION_SELECT | LNV_SEM_ACTION_DESELECT));

    /* Multi-select row 0 and row 1, then deselect row 0. */
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, kids[0], LNV_SEM_ACTION_SELECT, NULL));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, kids[1], LNV_SEM_ACTION_SELECT, NULL));
    LNV_CHECK_EQ_U64(lnv_list_view_selected_count(ui, lv), 2u);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, kids[0], LNV_SEM_ACTION_DESELECT, NULL));
    LNV_CHECK_EQ_U64(lnv_list_view_selected_count(ui, lv), 1u);
    LNV_CHECK(lnv_list_view_is_selected(ui, lv, 1u));
    LNV_CHECK(!lnv_list_view_is_selected(ui, lv, 0u));

    /* Scroll to 50% via LNV_SEM_ACTION_SCROLL -> realized rows jump near 500,000 without full materialization. */
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_POINT;
    pv.u.vec2 = lnv_vec2(-1.0f, 50.0f);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(lv), LNV_SEM_ACTION_SCROLL, &pv));
    semex_step(ui, 400.0f, 400.0f, t);

    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(lv), &info));
    LNV_CHECK_NEAR(info.scroll_v_percent, 50.0f, 0.5f);

    n_kids = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(lv), kids, 64u);
    LNV_CHECK(n_kids >= 10u && n_kids <= 64u);
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, kids[0], &info));
    LNV_CHECK(info.pos_in_set > 490000u && info.pos_in_set < 510000u);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* ---- 4. ScrollView, TextField, Dialog, MenuItem, RadioButton, LiveRegion & Announce --------- */

static void test_widgets_extended_semantics_and_live_region(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, col, sv, tall, tf, dlg, menu, mi, sub, rb, status;
    LnvSemanticInfo info;
    SemEvLog log;
    LnvValue pv;
    int64_t t = 16000000LL;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &tall) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DIALOG, &dlg) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU, &menu) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU, &sub) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &rb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &status) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tall, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tall, LNV_PROP_HEIGHT, lnv_length_dp(500.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, sv, tall));

    LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "Hello World"));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));

    LNV_CHECK_OK(lnv_node_set_string(ui, dlg, LNV_PROP_TITLE, "Confirm"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, dlg, LNV_PROP_MODAL, true));

    LNV_CHECK_OK(lnv_node_set_string(ui, mi, LNV_PROP_TEXT, "Export"));
    {
        LnvValue nv;
        memset(&nv, 0, sizeof(nv));
        nv.type = LNV_VALUE_NODE;
        nv.u.node = sub;
        LNV_CHECK_OK(lnv_node_set(ui, mi, LNV_PROP_SUBMENU, &nv));
    }
    LNV_CHECK_OK(lnv_node_append(ui, menu, mi));

    LNV_CHECK_OK(lnv_node_set_string(ui, rb, LNV_PROP_TEXT, "Option A"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, status, LNV_PROP_ACCESSIBLE_LIVE_REGION, LNV_LIVE_POLITE));
    LNV_CHECK_OK(lnv_node_set_string(ui, status, LNV_PROP_TEXT, "Ready"));

    LNV_CHECK_OK(lnv_node_append(ui, col, sv));
    LNV_CHECK_OK(lnv_node_append(ui, col, tf));
    LNV_CHECK_OK(lnv_node_append(ui, col, rb));
    LNV_CHECK_OK(lnv_node_append(ui, col, status));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));

    semex_step(ui, 600.0f, 400.0f, t);
    t += 16000000LL;

    /* ScrollView scroll metadata & SCROLL action. */
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(sv), &info));
    LNV_CHECK_NEAR(info.scroll_v_percent, 0.0f, 0.5f);
    LNV_CHECK_NEAR(info.scroll_v_view_percent, 20.0f, 1.0f);
    LNV_CHECK((info.base.actions & LNV_SEM_ACTION_SCROLL) != 0u);
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_POINT;
    pv.u.vec2 = lnv_vec2(-1.0f, 50.0f);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(sv), LNV_SEM_ACTION_SCROLL, &pv));
    semex_step(ui, 600.0f, 400.0f, t);
    t += 16000000LL;
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(sv), &info));
    LNV_CHECK_NEAR(info.scroll_v_percent, 50.0f, 1.0f);

    /* Dialog modal flag. */
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(dlg), &info));
    LNV_CHECK((info.flags & LNV_SEM_FLAG_IS_MODAL) != 0u);
    LNV_CHECK_OK(lnv_node_set_bool(ui, dlg, LNV_PROP_MODAL, false));
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(dlg), &info));
    LNV_CHECK((info.flags & LNV_SEM_FLAG_IS_MODAL) == 0u);

    /* MenuItem submenu EXPAND / COLLAPSE. */
    LNV_CHECK_OK(lnv_menu_open(ui, menu, rb, LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)));
    semex_step(ui, 600.0f, 400.0f, t);
    t += 16000000LL;
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(mi), &info));
    LNV_CHECK((info.base.actions & (LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE)) ==
              (LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE));
    LNV_CHECK((info.base.states & LNV_SEM_STATE_EXPANDED) == 0u);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(mi), LNV_SEM_ACTION_EXPAND, NULL));
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(mi), &info));
    LNV_CHECK((info.base.states & LNV_SEM_STATE_EXPANDED) != 0u);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(mi), LNV_SEM_ACTION_COLLAPSE, NULL));
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(mi), &info));
    LNV_CHECK((info.base.states & LNV_SEM_STATE_EXPANDED) == 0u);
    lnv_menu_close(ui, menu);

    /* RadioButton SELECT action & SELECTED state. */
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(rb), LNV_SEM_ACTION_SELECT, NULL));
    semex_step(ui, 600.0f, 400.0f, t);
    t += 16000000LL;
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(rb), &info));
    LNV_CHECK((info.base.states & LNV_SEM_STATE_SELECTED) != 0u);

    /* TextField selection + Ctrl+A TEXT_SEL_CHANGED + password masking. */
    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, semex_observer, &log));
    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
    {
        LnvEvent ke;
        memset(&ke, 0, sizeof(ke));
        ke.type = LNV_EVENT_KEY_DOWN;
        ke.timestamp_ns = t;
        ke.u.key.key = (LnvKey)'a';
#ifdef __APPLE__
        ke.u.key.mods = LNV_MOD_SUPER;
#else
        ke.u.key.mods = LNV_MOD_CTRL;
#endif
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ke));
    }
    semex_step(ui, 600.0f, 400.0f, t);
    t += 16000000LL;
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(tf), &info));
    LNV_CHECK(info.has_text_selection);
    LNV_CHECK_EQ_U64(info.text_sel_start, 0u);
    LNV_CHECK_EQ_U64(info.text_sel_end, 11u);
    LNV_CHECK((info.flags & LNV_SEM_FLAG_IS_PASSWORD) == 0u);
    LNV_CHECK(log.text_sel_cnt >= 1u);

    LNV_CHECK_OK(lnv_node_set_bool(ui, tf, LNV_PROP_PASSWORD, true));
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(tf), &info));
    LNV_CHECK((info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u);
    LNV_CHECK(info.base.value_text == NULL);
    LNV_CHECK(!info.has_text_selection);

    /* Live region property update + explicit announce validation. */
    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_node_set_string(ui, status, LNV_PROP_TEXT, "Saved 42 tracks"));
    semex_step(ui, 600.0f, 400.0f, t);
    t += 16000000LL;
    LNV_CHECK_EQ_U64(log.live_cnt, 1u);
    LNV_CHECK_EQ_U64(log.last_live_pol, LNV_LIVE_POLITE);
    LNV_CHECK(strcmp(log.last_announce, "Saved 42 tracks") == 0);

    /* Announce validation: invalid UTF-8, > 1024 bytes, invalid politeness. */
    {
        unsigned char bad_utf8[4] = {0xFFu, 0xFEu, 0u, 0u};
        char too_long[LNV_UI_MAX_ANNOUNCE_BYTES + 8u];
        memset(too_long, 'a', LNV_UI_MAX_ANNOUNCE_BYTES + 2u);
        too_long[LNV_UI_MAX_ANNOUNCE_BYTES + 2u] = '\0';
        LNV_CHECK_EQ_INT(lnv_ui_semantic_announce(ui, lnv_semantic_id_node(status), LNV_LIVE_ASSERTIVE,
                                                  (const char *)bad_utf8),
                         LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_ui_semantic_announce(ui, lnv_semantic_id_node(status), LNV_LIVE_ASSERTIVE, too_long),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_ui_semantic_announce(ui, lnv_semantic_id_node(status), 99u, "hi"),
                         LNV_ERR_INVALID_ARGUMENT);
    }
    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_ui_semantic_announce(ui, lnv_semantic_id_node(status), LNV_LIVE_ASSERTIVE, "Error occurred"));
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    semex_step(ui, 600.0f, 400.0f, t);
    LNV_CHECK_EQ_U64(log.live_cnt, 1u);
    LNV_CHECK_EQ_U64(log.last_live_pol, LNV_LIVE_ASSERTIVE);
    LNV_CHECK(strcmp(log.last_announce, "Error occurred") == 0);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* ---- 5. Delta Observer: Dedup, Steady-State Zero-Alloc, 4096 Collapse, Teardown & Compat ---- */

typedef struct SemLegacyCb {
    uint32_t size;
    LnvResult (*init)(const LnvWidgetSelf *self);
    void (*fini)(const LnvWidgetSelf *self);
    LnvMeasureResult (*measure)(const LnvWidgetSelf *self, LnvConstraints constraints);
    void (*arrange)(const LnvWidgetSelf *self, LnvRect content_rect);
    void (*draw)(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds);
    bool (*event)(const LnvWidgetSelf *self, LnvUiEvent *event);
    void (*semantics)(const LnvWidgetSelf *self, LnvSemantics *out);
    void (*property_changed)(const LnvWidgetSelf *self, LnvPropId prop);
    bool (*hit_test)(const LnvWidgetSelf *self, LnvVec2 local_point);
} SemLegacyCb;

static void test_observer_dedup_overflow_zero_alloc_and_compat(void)
{
    LnvTrackingAllocator ta;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, sl, btn1, btn2;
    SemEvLog log;
    int64_t t = 16000000LL;
    uint32_t i;

    LNV_REQUIRE(lnv_tracking_allocator_init(&ta, NULL) == LNV_OK);
    cd.allocator = &ta.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);

    /* Forward-compat: custom widget with legacy pre-RFC-0017 LnvWidgetCallbacks size registers cleanly. */
    {
        SemLegacyCb lcb;
        LnvWidgetClassDesc wd;
        LnvWidgetClassId cid = 0u;
        memset(&lcb, 0, sizeof(lcb));
        lcb.size = (uint32_t)sizeof(lcb);
        memset(&wd, 0, sizeof(wd));
        wd.size = (uint32_t)sizeof(wd);
        wd.name = "LegacyCustomWidget";
        wd.base = "Control";
        wd.content = LNV_CONTENT_NONE;
        wd.callbacks = (const LnvWidgetCallbacks *)&lcb;
        LNV_CHECK_OK(lnv_ui_register_widget(ui, &wd, &cid));
        LNV_CHECK(cid >= LNV_UI_CUSTOM_ID_FIRST);
    }

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SLIDER, &sl) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, btn1, LNV_PROP_TEXT, "One"));
    LNV_CHECK_OK(lnv_node_set_string(ui, btn2, LNV_PROP_TEXT, "Two"));
    LNV_CHECK_OK(lnv_node_append(ui, root, sl));
    LNV_CHECK_OK(lnv_node_append(ui, root, btn1));
    LNV_CHECK_OK(lnv_node_append(ui, root, btn2));

    /* Warm up style sets (including Button:focused) with NO observer, then verify 0 steady-state allocs. */
    LNV_CHECK_OK(lnv_node_set_float(ui, sl, LNV_PROP_VALUE, 1.0f));
    LNV_CHECK_OK(lnv_node_focus(ui, btn1, LNV_FOCUS_PROGRAM));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    LNV_CHECK_OK(lnv_node_focus(ui, btn2, LNV_FOCUS_PROGRAM));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    {
        LnvAllocStats before, after;
        lnv_tracking_allocator_stats(&ta, &before);
        for (i = 0u; i < 10u; ++i) {
            LNV_CHECK_OK(lnv_node_set_float(ui, sl, LNV_PROP_VALUE, (float)(i * 5u)));
            LNV_CHECK_OK(lnv_node_focus(ui, (i & 1u) ? btn1 : btn2, LNV_FOCUS_PROGRAM));
            LNV_CHECK_OK(lnv_ui_semantic_announce(ui, lnv_semantic_id_node(btn1), LNV_LIVE_POLITE, "ignored"));
            semex_step(ui, 400.0f, 300.0f, t);
            t += 16000000LL;
        }
        lnv_tracking_allocator_stats(&ta, &after);
        LNV_CHECK_EQ_U64(after.total_count - before.total_count, 0u);
    }

    /* Register observer + warm up 1 frame. */
    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, semex_observer, &log));
    LNV_CHECK_OK(lnv_node_set_float(ui, sl, LNV_PROP_VALUE, 1.0f));
    LNV_CHECK_OK(lnv_node_focus(ui, btn1, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_ui_semantic_announce(ui, lnv_semantic_id_node(btn1), LNV_LIVE_POLITE, "Warmup message"));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;

    /* Dedup: 20 value changes on same slider in 1 frame -> 1 VALUE_CHANGED event. */
    memset(&log, 0, sizeof(log));
    for (i = 0u; i < 20u; ++i) {
        LNV_CHECK_OK(lnv_node_set_float(ui, sl, LNV_PROP_VALUE, (float)(10u + i)));
    }
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    LNV_CHECK_EQ_U64(log.value_cnt, 1u);

    /* Steady-state zero allocation with observer active across 30 frames. */
    {
        LnvAllocStats before, after;
        lnv_tracking_allocator_stats(&ta, &before);
        for (i = 0u; i < 30u; ++i) {
            LNV_CHECK_OK(lnv_node_set_float(ui, sl, LNV_PROP_VALUE, (float)(i % 100u)));
            LNV_CHECK_OK(lnv_node_focus(ui, (i & 1u) ? btn2 : btn1, LNV_FOCUS_PROGRAM));
            LNV_CHECK_OK(lnv_ui_semantic_announce(ui, lnv_semantic_id_node(btn1), LNV_LIVE_POLITE, "Ping"));
            semex_step(ui, 400.0f, 300.0f, t);
            t += 16000000LL;
        }
        lnv_tracking_allocator_stats(&ta, &after);
        LNV_CHECK_EQ_U64(after.total_count - before.total_count, 0u);
    }

    /* 4096 overflow collapse: mutate 4500 distinct sliders + focus + destroy 3 nodes in 1 frame. */
    {
        LnvNode burst_col;
        LnvNode to_kill[3];
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &burst_col) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, root, burst_col));
        for (i = 0u; i < 4500u; ++i) {
            LnvNode b;
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SLIDER, &b) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(ui, burst_col, b));
            if (i < 3u) to_kill[i] = b;
        }
        semex_step(ui, 400.0f, 300.0f, t);
        t += 16000000LL;

        memset(&log, 0, sizeof(log));
        {
            LnvNode ch = lnv_node_first_child(ui, burst_col);
            uint32_t k = 0u;
            while (!lnv_node_is_null(ch)) {
                LnvNode next = lnv_node_next_sibling(ui, ch);
                LNV_CHECK_OK(lnv_node_set_float(ui, ch, LNV_PROP_VALUE, (float)(k % 50u + 1u)));
                ch = next;
                k++;
            }
        }
        LNV_CHECK_OK(lnv_node_focus(ui, btn1, LNV_FOCUS_PROGRAM));
        for (i = 0u; i < 3u; ++i) lnv_node_destroy(ui, to_kill[i]);

        semex_step(ui, 400.0f, 300.0f, t);
        t += 16000000LL;

        /* Collapsed to 1 root STRUCTURE_CHANGED + 1 latest FOCUS_CHANGED + all 3 NODE_DESTROYED! */
        LNV_CHECK_EQ_U64(log.struct_cnt, 1u);
        LNV_CHECK(lnv_semantic_id_equal(log.last_struct, lnv_semantic_id_node(root)));
        LNV_CHECK_EQ_U64(log.focus_cnt, 1u);
        LNV_CHECK(lnv_semantic_id_equal(log.last_focus, lnv_semantic_id_node(btn1)));
        LNV_CHECK_EQ_U64(log.destroy_cnt, 3u);
        LNV_CHECK_EQ_U64(log.value_cnt, 0u);
    }

    /* Teardown safety: lnv_ui_destroy MUST NOT invoke registered observer (RFC-0017 §3.2). */
    memset(&log, 0, sizeof(log));
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(log.batch_calls, 0u);
    LNV_CHECK_EQ_U64(log.total, 0u);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats end_st;
        lnv_tracking_allocator_stats(&ta, &end_st);
        LNV_CHECK_EQ_U64(end_st.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&ta);
}

/* ---- 6. Semantic STATE_CHANGED bit mapping & property old/new diff (KI-097 / 10#7) ---------- */

typedef struct SemStateRec {
    LnvSemanticId id;
    uint32_t old_states;
    uint32_t new_states;
} SemStateRec;

typedef struct SemStateLog {
    SemStateRec recs[32];
    uint32_t count;
} SemStateLog;

static void semex_state_observer(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    SemStateLog *log = (SemStateLog *)user;
    uint32_t i;
    (void)ui;
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_STATE_CHANGED && log->count < 32u) {
            log->recs[log->count].id = events[i].id;
            log->recs[log->count].old_states = events[i].old_states;
            log->recs[log->count].new_states = events[i].new_states;
            log->count++;
        }
    }
}

static const SemStateRec *semex_find_state_rec(const SemStateLog *log, LnvNode node)
{
    LnvSemanticId target = lnv_semantic_id_node(node);
    uint32_t i;
    for (i = 0u; i < log->count; ++i) {
        if (lnv_semantic_id_equal(log->recs[i].id, target)) return &log->recs[i];
    }
    return NULL;
}

static void test_state_changed_bits_and_prop_diffs(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, panel, btn, cb, tf;
    SemStateLog log;
    const SemStateRec *rec;
    int64_t t = 16000000LL;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &panel) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, panel, btn));
    LNV_CHECK_OK(lnv_node_append(ui, root, panel));
    LNV_CHECK_OK(lnv_node_append(ui, root, cb));
    LNV_CHECK_OK(lnv_node_append(ui, root, tf));

    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;

    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, semex_state_observer, &log));

    /* 1. lnv_node_set_state must emit LNV_SEM_STATE_* (not raw LNV_STATE_* bits). */
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_CHECKED, true));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    rec = semex_find_state_rec(&log, btn);
    LNV_REQUIRE(rec != NULL);
    LNV_CHECK_EQ_U64(rec->old_states & (LNV_SEM_STATE_CHECKED | LNV_SEM_STATE_REQUIRED), 0u);
    LNV_CHECK_EQ_U64(rec->new_states & LNV_SEM_STATE_CHECKED, LNV_SEM_STATE_CHECKED);
    LNV_CHECK_EQ_U64(rec->new_states & LNV_SEM_STATE_REQUIRED, 0u);

    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_SELECTED, true));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    rec = semex_find_state_rec(&log, btn);
    LNV_REQUIRE(rec != NULL);
    LNV_CHECK_EQ_U64((rec->old_states ^ rec->new_states), LNV_SEM_STATE_SELECTED);
    LNV_CHECK_EQ_U64(rec->new_states & LNV_SEM_STATE_INVALID, 0u);

    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_node_set_state(ui, btn, LNV_STATE_INVALID, true));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    rec = semex_find_state_rec(&log, btn);
    LNV_REQUIRE(rec != NULL);
    LNV_CHECK_EQ_U64((rec->old_states ^ rec->new_states), LNV_SEM_STATE_INVALID);

    /* 2. Property-driven semantic state changes must carry true old_states != new_states. */
    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_node_set_bool(ui, cb, LNV_PROP_CHECKED, true));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    rec = semex_find_state_rec(&log, cb);
    LNV_REQUIRE(rec != NULL);
    LNV_CHECK((rec->old_states & LNV_SEM_STATE_CHECKED) == 0u);
    LNV_CHECK((rec->new_states & LNV_SEM_STATE_CHECKED) != 0u);

    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_node_set_bool(ui, cb, LNV_PROP_INDETERMINATE, true));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    rec = semex_find_state_rec(&log, cb);
    LNV_REQUIRE(rec != NULL);
    LNV_CHECK((rec->old_states & LNV_SEM_STATE_MIXED) == 0u);
    LNV_CHECK((rec->new_states & LNV_SEM_STATE_MIXED) != 0u);

    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_node_set_bool(ui, tf, LNV_PROP_READ_ONLY, true));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    rec = semex_find_state_rec(&log, tf);
    LNV_REQUIRE(rec != NULL);
    LNV_CHECK((rec->old_states & LNV_SEM_STATE_READ_ONLY) == 0u);
    LNV_CHECK((rec->new_states & LNV_SEM_STATE_READ_ONLY) != 0u);

    /* 3. Disabling parent propagates LNV_SEM_STATE_DISABLED (not READ_ONLY) to child button. */
    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_node_set_bool(ui, panel, LNV_PROP_ENABLED, false));
    semex_step(ui, 400.0f, 300.0f, t);
    rec = semex_find_state_rec(&log, btn);
    LNV_REQUIRE(rec != NULL);
    LNV_CHECK((rec->old_states & LNV_SEM_STATE_DISABLED) == 0u);
    LNV_CHECK((rec->new_states & LNV_SEM_STATE_DISABLED) != 0u);
    LNV_CHECK((rec->new_states & LNV_SEM_STATE_READ_ONLY) == 0u);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* ---- 7. Re-entrant semantics callback (self-destroy & handle-table/prop-table growth) ------- */

typedef struct SemReentryState {
    uint32_t dummy;
} SemReentryState;

typedef struct SemReentryCtrl {
    bool destroy_self;
    LnvNode destroy;             /* this one, in the next call */
    bool grow_tables;
    uint32_t calls;
    uint32_t grow_tag;
} SemReentryCtrl;

static SemReentryCtrl g_sem_reentry;

static void sem_reentry_cb(const LnvWidgetSelf *self, LnvSemantics *io_sem)
{
    (void)io_sem;
    g_sem_reentry.calls++;
    if (g_sem_reentry.destroy_self) {
        g_sem_reentry.destroy_self = false;
        lnv_node_destroy(self->ui, self->node);
        return;
    }
    if (g_sem_reentry.destroy.id != 0u) {
        const LnvNode gone = g_sem_reentry.destroy;
        g_sem_reentry.destroy.id = 0u;
        lnv_node_destroy(self->ui, gone);
        return;
    }
    if (g_sem_reentry.grow_tables) {
        uint32_t i;
        char wname[48];
        char pname[48];
        LnvPropertyDesc pd;
        LnvWidgetClassDesc wd;
        LnvWidgetClassId extra_cid = 0u;
        g_sem_reentry.grow_tables = false;
        /* Force ui->nodes handle table reallocation so every raw LnvUiNode_* pointer becomes dangling. */
        for (i = 0u; i < 300u; ++i) {
            LnvNode tmp;
            if (lnv_node_create(self->ui, LNV_WIDGET_PANEL, &tmp) == LNV_OK) {
                (void)lnv_node_append(self->ui, lnv_ui_root(self->ui), tmp);
            }
        }
        /* Force ui->props registry growth so every raw LnvUiPropEntry_* pointer may relocate. */
        g_sem_reentry.grow_tag++;
        snprintf(wname, sizeof(wname), "SemGrowDynWidget%u", (unsigned)g_sem_reentry.grow_tag);
        snprintf(pname, sizeof(pname), "semGrowDynProp%u", (unsigned)g_sem_reentry.grow_tag);
        memset(&pd, 0, sizeof(pd));
        pd.name = pname;
        pd.type = LNV_VALUE_FLOAT;
        pd.default_value.type = LNV_VALUE_FLOAT;
        pd.default_value.u.f = 1.0f;
        pd.min_value = -INFINITY;
        pd.max_value = INFINITY;
        memset(&wd, 0, sizeof(wd));
        wd.size = (uint32_t)sizeof(wd);
        wd.name = wname;
        wd.base = "Node";
        wd.properties = &pd;
        wd.property_count = 1u;
        (void)lnv_ui_register_widget(self->ui, &wd, &extra_cid);
    }
}

static LnvResult sem_reentry_register(LnvUi *ui, LnvWidgetClassId *out_cid)
{
    static LnvWidgetCallbacks cbs;
    LnvWidgetClassDesc desc;
    memset(&cbs, 0, sizeof(cbs));
    cbs.size = (uint32_t)sizeof(cbs);
    cbs.semantics = sem_reentry_cb;
    memset(&desc, 0, sizeof(desc));
    desc.size = (uint32_t)sizeof(desc);
    desc.name = "SemReentryWidget";
    desc.base = "Control";
    desc.state_size = (uint32_t)sizeof(SemReentryState);
    desc.state_align = (uint32_t)LNV_ALIGNOF(SemReentryState);
    desc.callbacks = &cbs;
    return lnv_ui_register_widget(ui, &desc, out_cid);
}

static void test_reentry_semantics_callback_destroy_and_grow(void)
{
    LnvTrackingAllocator ta;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassId cid = 0u;
    LnvNode root, parent, w;
    LnvTheme *t_light = NULL;
    LnvTheme *t_dark = NULL;
    SemStateLog log;
    int64_t t = 16000000LL;

    memset(&g_sem_reentry, 0, sizeof(g_sem_reentry));
    lnv_tracking_allocator_init(&ta, NULL);
    cd.allocator = &ta.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(sem_reentry_register(ui, &cid) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &t_light) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, NULL, &t_dark) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(ui, t_light));

    root = lnv_ui_root(ui);
    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, semex_state_observer, &log));

    /* 1a. Self-destroy inside semantics callback during lnv_node_set_bool(LNV_PROP_ENABLED). */
    LNV_REQUIRE(lnv_node_create(ui, cid, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, w));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    g_sem_reentry.destroy_self = true;
    LNV_CHECK_OK(lnv_node_set_bool(ui, w, LNV_PROP_ENABLED, false));
    LNV_CHECK(!lnv_node_is_valid(ui, w));

    /* 1b. Self-destroy inside semantics callback during lnv_node_set_bool(LNV_PROP_FOCUSABLE). */
    LNV_REQUIRE(lnv_node_create(ui, cid, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, w));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    g_sem_reentry.destroy_self = true;
    LNV_CHECK_OK(lnv_node_set_bool(ui, w, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK(!lnv_node_is_valid(ui, w));

    /* 1c. Self-destroy inside semantics callback during lnv_node_set_state(LNV_STATE_CHECKED). */
    LNV_REQUIRE(lnv_node_create(ui, cid, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, w));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    g_sem_reentry.destroy_self = true;
    LNV_CHECK_OK(lnv_node_set_state(ui, w, LNV_STATE_CHECKED, true));
    LNV_CHECK(!lnv_node_is_valid(ui, w));

    /* 1d. Self-destroy inside semantics callback during theme switch (lnv_uistyle_apply_node_). */
    LNV_REQUIRE(lnv_node_create(ui, cid, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, w));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    LNV_CHECK_OK(lnv_ui_set_theme(ui, t_dark));
    g_sem_reentry.destroy_self = true;
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    LNV_CHECK(!lnv_node_is_valid(ui, w));

    /* 1e. Self-destroy inside semantics callback during parent disabled propagation (reconcile_rec_). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &parent) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, cid, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, parent, w));
    LNV_CHECK_OK(lnv_node_append(ui, root, parent));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    LNV_CHECK_OK(lnv_node_set_bool(ui, parent, LNV_PROP_ENABLED, false));
    g_sem_reentry.destroy_self = true;
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    LNV_CHECK(!lnv_node_is_valid(ui, w));
    lnv_node_destroy(ui, parent);

    /* 2. Node-pool + prop-registry growth inside semantics callback across set/clear/set_state/reconcile/theme. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &parent) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, cid, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, parent, w));
    LNV_CHECK_OK(lnv_node_append(ui, root, parent));
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;

    g_sem_reentry.grow_tables = true;
    LNV_CHECK_OK(lnv_node_set_bool(ui, w, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK(lnv_node_is_valid(ui, w));

    g_sem_reentry.grow_tables = true;
    LNV_CHECK_OK(lnv_node_clear(ui, w, LNV_PROP_FOCUSABLE));
    LNV_CHECK(lnv_node_is_valid(ui, w));

    g_sem_reentry.grow_tables = true;
    LNV_CHECK_OK(lnv_node_set_state(ui, w, LNV_STATE_SELECTED, true));
    LNV_CHECK(lnv_node_is_valid(ui, w));

    LNV_CHECK_OK(lnv_node_set_bool(ui, parent, LNV_PROP_ENABLED, false));
    g_sem_reentry.grow_tables = true;
    semex_step(ui, 400.0f, 300.0f, t);
    t += 16000000LL;
    LNV_CHECK(lnv_node_is_valid(ui, w));

    LNV_CHECK_OK(lnv_ui_set_theme(ui, t_light));
    g_sem_reentry.grow_tables = true;
    semex_step(ui, 400.0f, 300.0f, t);
    LNV_CHECK(lnv_node_is_valid(ui, w));
    LNV_CHECK(g_sem_reentry.calls >= 10u);

    lnv_theme_release(t_light);
    lnv_theme_release(t_dark);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats end_st;
        lnv_tracking_allocator_stats(&ta, &end_st);
        LNV_CHECK_EQ_U64(end_st.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&ta);
}

/* [10#13] Destroying a widget with > 64 virtual children (e.g. TabView with 70 tabs) must emit
   NODE_DESTROYED for every virtual child, not truncate silently at 64. */
typedef struct VirtualDestroyCounter {
    uint32_t virtual_destroyed;
    uint32_t owner_destroyed;
    LnvNode target;
} VirtualDestroyCounter;

static void qa_vdestroy_observer(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    VirtualDestroyCounter *c = (VirtualDestroyCounter *)user;
    uint32_t i;
    (void)ui;
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_NODE_DESTROYED && lnv_node_eq(events[i].id.node, c->target)) {
            if (events[i].id.sub_id != 0u) c->virtual_destroyed++;
            else c->owner_destroyed++;
        }
    }
}

static void test_qa_destroy_many_virtual_children(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, tv;
    VirtualDestroyCounter cnt;
    uint32_t i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);
    root = lnv_ui_root(ui);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, tv) == LNV_OK);
    for (i = 0u; i < 70u; ++i) {
        LnvNode page;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &page) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, tv, page) == LNV_OK);
    }
    semex_step(ui, 400.0f, 300.0f, 16000000LL);

    memset(&cnt, 0, sizeof(cnt));
    cnt.target = tv;
    LNV_REQUIRE(lnv_ui_set_semantic_observer(ui, qa_vdestroy_observer, &cnt) == LNV_OK);

    lnv_node_destroy(ui, tv);
    semex_step(ui, 400.0f, 300.0f, 32000000LL);

    LNV_CHECK_EQ_U64(cnt.owner_destroyed, 1u);
    LNV_CHECK_EQ_U64(cnt.virtual_destroyed, 70u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* [10#13] Repeated announcements on the same source in one frame and announcements after queue
   overflow must not grow ui->sem_str_buf unboundedly. */
static void test_qa_announce_dedup_and_overflow_bounded(void)
{
    LnvTrackingAllocator ta;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, btn;
    SemEvLog log;
    char msg[512];
    uint32_t i;

    lnv_tracking_allocator_init(&ta, NULL);
    cd.allocator = &ta.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, btn) == LNV_OK);
    semex_step(ui, 400.0f, 300.0f, 16000000LL);

    memset(&log, 0, sizeof(log));
    LNV_REQUIRE(lnv_ui_set_semantic_observer(ui, semex_observer, &log) == LNV_OK);

    /* Part 1: 500 announcements on the same node in one frame must stay bounded (overwrite/reuse). */
    {
        LnvAllocStats before, after;
        memset(msg, 'A', 500u);
        msg[500] = '\0';
        LNV_CHECK_OK(lnv_ui_semantic_announce(ui, lnv_semantic_id_node(btn), LNV_LIVE_POLITE, msg));
        lnv_tracking_allocator_stats(&ta, &before);
        for (i = 0u; i < 500u; ++i) {
            (void)snprintf(msg, sizeof(msg), "msg-%04u-", (unsigned)i);
            memset(msg + 9, 'B', 490u);
            msg[499] = '\0';
            LNV_CHECK_OK(lnv_ui_semantic_announce(ui, lnv_semantic_id_node(btn), LNV_LIVE_ASSERTIVE, msg));
        }
        lnv_tracking_allocator_stats(&ta, &after);
        /* Without reuse/dedup-before-copy, 500 * 500 bytes = 250 KiB would be appended to sem_str_buf. */
        LNV_CHECK(after.live_bytes <= before.live_bytes + 4096u);
    }
    semex_step(ui, 400.0f, 300.0f, 32000000LL);
    LNV_CHECK_EQ_U64(log.live_cnt, 1u);
    LNV_CHECK(strncmp(log.last_announce, "msg-0499-", 9u) == 0);

    /* Part 2: Once sem_events overflows, further announcements must not allocate or copy strings. */
    {
        LnvNode burst_col;
        LnvAllocStats before, after;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &burst_col) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, root, burst_col) == LNV_OK);
        for (i = 0u; i < 4200u; ++i) {
            LnvNode s;
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SLIDER, &s) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, burst_col, s) == LNV_OK);
        }
        semex_step(ui, 400.0f, 300.0f, 48000000LL);
        {
            LnvNode ch = lnv_node_first_child(ui, burst_col);
            uint32_t k = 0u;
            while (!lnv_node_is_null(ch)) {
                LnvNode next = lnv_node_next_sibling(ui, ch);
                LNV_CHECK_OK(lnv_node_set_float(ui, ch, LNV_PROP_VALUE, (float)(k % 50u + 1u)));
                ch = next;
                k++;
            }
        }
        lnv_tracking_allocator_stats(&ta, &before);
        memset(msg, 'Z', 500u);
        msg[500] = '\0';
        for (i = 0u; i < 200u; ++i) {
            LNV_CHECK_OK(lnv_ui_semantic_announce(ui, lnv_semantic_id_node(btn), LNV_LIVE_POLITE, msg));
        }
        lnv_tracking_allocator_stats(&ta, &after);
        LNV_CHECK_EQ_U64(after.live_bytes, before.live_bytes);
        LNV_CHECK_EQ_U64(after.total_count, before.total_count);
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats end_st;
        lnv_tracking_allocator_stats(&ta, &end_st);
        LNV_CHECK_EQ_U64(end_st.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&ta);
}

/* ---- 8. Re-entrancy: destroy/mutate inside semantic_info & semantic_action (#257 follow-up) ---- */

typedef struct SemInfoActionReentry_ {
    bool destroy_in_info_real;
    bool replace_name_in_info_real;
    bool destroy_in_info_virtual;
    bool destroy_in_action_real_fallthrough;
    bool destroy_in_action_virtual;
    LnvNode instead;             /* what goes in semantic_info, if not the node itself */
} SemInfoActionReentry_;

static SemInfoActionReentry_ g_sem_ia_reentry;

static uint32_t sem_ia_virtual_children(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    (void)self;
    if (out_sub_ids != NULL && max >= 1u) out_sub_ids[0] = 1u;
    return 1u;
}

static LnvResult sem_ia_info(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *out_info)
{
    if (sub_id == 0u) {
        out_info->base.role = LNV_ROLE_BUTTON;
        out_info->base.actions |= LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_SET_VALUE;
        if (g_sem_ia_reentry.destroy_in_info_real) {
            g_sem_ia_reentry.destroy_in_info_real = false;
            lnv_node_destroy(self->ui, g_sem_ia_reentry.instead.id != 0u ? g_sem_ia_reentry.instead : self->node);
        } else if (g_sem_ia_reentry.replace_name_in_info_real) {
            uint32_t i;
            g_sem_ia_reentry.replace_name_in_info_real = false;
            /* Grow node pool to relocate LnvUiNode_* storage, and replace accessibleName. */
            for (i = 0u; i < 300u; ++i) {
                LnvNode tmp;
                if (lnv_node_create(self->ui, LNV_WIDGET_PANEL, &tmp) == LNV_OK) {
                    (void)lnv_node_append(self->ui, lnv_ui_root(self->ui), tmp);
                }
            }
            (void)lnv_node_set_string(self->ui, self->node, LNV_PROP_ACCESSIBLE_NAME, "ReplacedNameAfterCallback");
        }
        return LNV_OK;
    }
    if (sub_id == 1u) {
        out_info->base.role = LNV_ROLE_BUTTON;
        out_info->base.name = "VirtualChild";
        out_info->base.actions |= LNV_SEM_ACTION_CLICK;
        if (g_sem_ia_reentry.destroy_in_info_virtual) {
            g_sem_ia_reentry.destroy_in_info_virtual = false;
            lnv_node_destroy(self->ui, g_sem_ia_reentry.instead.id != 0u ? g_sem_ia_reentry.instead : self->node);
        }
        return LNV_OK;
    }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult sem_ia_action(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    (void)action;
    (void)arg;
    if (sub_id == 0u && g_sem_ia_reentry.destroy_in_action_real_fallthrough) {
        g_sem_ia_reentry.destroy_in_action_real_fallthrough = false;
        lnv_node_destroy(self->ui, self->node);
        /* Returning UNSUPPORTED exercises the fallthrough path after semantic_action. */
        return LNV_ERR_UNSUPPORTED;
    }
    if (sub_id == 1u && g_sem_ia_reentry.destroy_in_action_virtual) {
        g_sem_ia_reentry.destroy_in_action_virtual = false;
        lnv_node_destroy(self->ui, self->node);
        return LNV_OK;
    }
    return LNV_ERR_UNSUPPORTED;
}

static void test_reentry_semantic_info_and_action_destroy(void)
{
    static LnvWidgetCallbacks cbs;
    LnvTrackingAllocator ta;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassDesc wc;
    LnvWidgetClassId cid = 0u;
    LnvNode root, w;
    LnvSemanticInfo info;
    LnvValue val;

    memset(&g_sem_ia_reentry, 0, sizeof(g_sem_ia_reentry));
    lnv_tracking_allocator_init(&ta, NULL);
    cd.allocator = &ta.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    memset(&cbs, 0, sizeof(cbs));
    cbs.size = (uint32_t)sizeof(cbs);
    cbs.semantic_virtual_children = sem_ia_virtual_children;
    cbs.semantic_info = sem_ia_info;
    cbs.semantic_action = sem_ia_action;
    memset(&wc, 0, sizeof(wc));
    wc.size = (uint32_t)sizeof(wc);
    wc.name = "SemInfoActionReentryWidget";
    wc.base = "Control";
    wc.callbacks = &cbs;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wc, &cid) == LNV_OK);
    root = lnv_ui_root(ui);

    /* 1. Self-destroy inside semantic_info(sub_id == 0) with accessibleName set. */
    LNV_REQUIRE(lnv_node_create(ui, cid, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, w, LNV_PROP_ACCESSIBLE_NAME, "InitialExplicitName"));
    LNV_CHECK_OK(lnv_node_append(ui, root, w));
    g_sem_ia_reentry.destroy_in_info_real = true;
    info = lnv_semantic_info_init();
    LNV_CHECK_EQ_INT(lnv_ui_semantic_info(ui, lnv_semantic_id_node(w), &info), LNV_ERR_STALE_HANDLE);
    LNV_CHECK(!lnv_node_is_valid(ui, w));

    /* 2. Replacing accessibleName + reallocating node pool inside semantic_info(sub_id == 0). */
    LNV_REQUIRE(lnv_node_create(ui, cid, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, w, LNV_PROP_ACCESSIBLE_NAME, "OldExplicitName"));
    LNV_CHECK_OK(lnv_node_append(ui, root, w));
    g_sem_ia_reentry.replace_name_in_info_real = true;
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(w), &info));
    LNV_REQUIRE(info.base.name != NULL);
    LNV_CHECK(strcmp(info.base.name, "ReplacedNameAfterCallback") == 0);
    lnv_node_destroy(ui, w);

    /* 3. Self-destroy inside semantic_info(sub_id == 1, virtual child). */
    LNV_REQUIRE(lnv_node_create(ui, cid, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, w));
    g_sem_ia_reentry.destroy_in_info_virtual = true;
    info = lnv_semantic_info_init();
    LNV_CHECK_EQ_INT(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(w, 1u), &info), LNV_ERR_STALE_HANDLE);
    LNV_CHECK(!lnv_node_is_valid(ui, w));

    /* 4. Self-destroy inside semantic_action(sub_id == 0) returning UNSUPPORTED (default fallthrough). */
    LNV_REQUIRE(lnv_node_create(ui, cid, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, w));
    g_sem_ia_reentry.destroy_in_action_real_fallthrough = true;
    memset(&val, 0, sizeof(val));
    val.type = LNV_VALUE_FLOAT;
    val.u.f = 1.0f;
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(w), LNV_SEM_ACTION_SET_VALUE, &val),
                     LNV_ERR_STALE_HANDLE);
    LNV_CHECK(!lnv_node_is_valid(ui, w));

    /* 5. Self-destroy inside semantic_action(sub_id == 1, virtual child). */
    LNV_REQUIRE(lnv_node_create(ui, cid, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, w));
    g_sem_ia_reentry.destroy_in_action_virtual = true;
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_virtual(w, 1u), LNV_SEM_ACTION_CLICK, NULL));
    LNV_CHECK(!lnv_node_is_valid(ui, w));

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats end_st;
        lnv_tracking_allocator_stats(&ta, &end_st);
        LNV_CHECK_EQ_U64(end_st.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&ta);
}

/* ---- PR E regression tests (36#1, 36#2 popup, 36#3) ----------------------------------------- */

typedef struct PrESetValCapture_ {
    bool fired;
    size_t old_len;
    char old_copy[512];
} PrESetValCapture_;

static void prE_val_changed_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    PrESetValCapture_ *c = (PrESetValCapture_ *)user;
    const LnvValueChangedEventArgs *va = (const LnvValueChangedEventArgs *)ev->args;
    LNV_UNUSED(ui);
    c->fired = true;
    if (va != NULL && va->old_value.type == LNV_VALUE_STRING && va->old_value.u.str.ptr != NULL) {
        c->old_len = va->old_value.u.str.len;
        if (c->old_len < sizeof(c->old_copy)) {
            memcpy(c->old_copy, va->old_value.u.str.ptr, c->old_len);
            c->old_copy[c->old_len] = '\0';
        }
    }
}

static LnvResult prE_pwd_sem_info_cb_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LNV_UNUSED(self); LNV_UNUSED(sub_id);
    io_info->flags |= LNV_SEM_FLAG_IS_PASSWORD;
    return LNV_OK;
}

typedef struct PrEPopupGuard_ {
    bool fired;
    bool grow_nodes;
    LnvNode target;
} PrEPopupGuard_;

static PrEPopupGuard_ g_prE_pop_guard;

static uint32_t prE_pop_content_vchildren_cb_(const LnvWidgetSelf *self, uint32_t *out_ids, uint32_t max)
{
    if (g_prE_pop_guard.grow_nodes && !g_prE_pop_guard.fired) {
        uint32_t i;
        g_prE_pop_guard.fired = true;
        for (i = 0u; i < 200u; ++i) {
            LnvNode tmp = {0u};
            if (lnv_node_create(self->ui, LNV_WIDGET_PANEL, &tmp) != LNV_OK) break;
        }
        if (g_prE_pop_guard.target.id != 0u) {
            lnv_node_destroy(self->ui, g_prE_pop_guard.target);
        }
    }
    if (out_ids != NULL && max > 0u) out_ids[0] = 1u;
    return 1u;
}

static void test_prE_set_value_old_string_password_live_and_popup(void)
{
    LnvTrackingAllocator ta;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, tf, pw, custom_pw, pop_parent, pop_content;
    LnvWidgetClassDesc pcd, pop_cd;
    LnvWidgetClassId pwd_cid = 0u, pop_cid = 0u;
    PrESetValCapture_ cap;
    LnvValue nv;
    SemEvLog log;
    char long_old[320];

    LNV_REQUIRE(lnv_tracking_allocator_init(&ta, NULL) == LNV_OK);
    cd.allocator = &ta.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    root = lnv_ui_root(ui);

    /* 36#1: SET_VALUE old_value string must stay valid (short stack path and >256 heap path). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, tf));
    LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "old_secret_12345_unique"));
    memset(&cap, 0, sizeof(cap));
    LNV_CHECK_OK(lnv_node_on(ui, tf, LNV_UI_EVENT_VALUE_CHANGED, 0u, prE_val_changed_cb_, &cap, NULL));
    memset(&nv, 0, sizeof(nv));
    nv.type = LNV_VALUE_STRING;
    nv.u.str.ptr = "new_val";
    nv.u.str.len = 7u;
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(tf), LNV_SEM_ACTION_SET_VALUE, &nv));
    LNV_CHECK(cap.fired);
    LNV_CHECK_EQ_U64(cap.old_len, strlen("old_secret_12345_unique"));
    LNV_CHECK(strcmp(cap.old_copy, "old_secret_12345_unique") == 0);

    memset(long_old, 'Q', sizeof(long_old) - 1u);
    long_old[sizeof(long_old) - 1u] = '\0';
    LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, long_old));
    memset(&cap, 0, sizeof(cap));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(tf), LNV_SEM_ACTION_SET_VALUE, &nv));
    LNV_CHECK(cap.fired);
    LNV_CHECK_EQ_U64(cap.old_len, sizeof(long_old) - 1u);
    LNV_CHECK(strcmp(cap.old_copy, long_old) == 0);
    lnv_node_destroy(ui, tf);

    /* 36#3: Password TextField and custom LNV_SEM_FLAG_IS_PASSWORD widget must NOT emit live-region plaintext. */
    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, semex_observer, &log));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &pw) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_bool(ui, pw, LNV_PROP_PASSWORD, true));
    LNV_CHECK_OK(lnv_node_set_enum(ui, pw, LNV_PROP_ACCESSIBLE_LIVE_REGION, LNV_LIVE_POLITE));
    LNV_CHECK_OK(lnv_node_append(ui, root, pw));
    LNV_CHECK_OK(lnv_node_set_string(ui, pw, LNV_PROP_TEXT, "hunter2_secret"));
    semex_step(ui, 400.0f, 300.0f, 16000000LL);
    LNV_CHECK_EQ_U64(log.live_cnt, 0u);
    lnv_node_destroy(ui, pw);

    {
        static LnvWidgetCallbacks pwd_cb;
        LnvPropertyDesc pwd_prop;
        memset(&pwd_cb, 0, sizeof(pwd_cb));
        pwd_cb.size = (uint32_t)sizeof(LnvWidgetCallbacks);
        pwd_cb.semantic_info = prE_pwd_sem_info_cb_;
        memset(&pcd, 0, sizeof(pcd));
        pcd.size = (uint32_t)sizeof(pcd);
        pcd.name = "PrECustomPwdWidget";
        pcd.semantic_role = LNV_ROLE_TEXT_FIELD;
        pcd.callbacks = &pwd_cb;
        memset(&pwd_prop, 0, sizeof(pwd_prop));
        pwd_prop.name = "text";
        pwd_prop.type = LNV_VALUE_STRING;
        pcd.properties = &pwd_prop;
        pcd.property_count = 1u;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &pcd, &pwd_cid) == LNV_OK);
    }
    LNV_REQUIRE(lnv_node_create(ui, pwd_cid, &custom_pw) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, custom_pw, LNV_PROP_ACCESSIBLE_LIVE_REGION, LNV_LIVE_POLITE));
    LNV_CHECK_OK(lnv_node_append(ui, root, custom_pw));
    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_node_set_string(ui, custom_pw, LNV_PROP_TEXT, "custom_secret"));
    semex_step(ui, 400.0f, 300.0f, 32000000LL);
    LNV_CHECK_EQ_U64(log.live_cnt, 0u);
    lnv_node_destroy(ui, custom_pw);

    /* 36#2 (ui_popup.c:264): hold callback_depth around lnv_uisem_notify_node_destroyed_ on popup close. */
    {
        static LnvWidgetCallbacks pop_cb;
        LnvPopupDesc pd;
        (void)pop_parent;
        memset(&pop_cb, 0, sizeof(pop_cb));
        pop_cb.size = (uint32_t)sizeof(LnvWidgetCallbacks);
        pop_cb.semantic_virtual_children = prE_pop_content_vchildren_cb_;
        memset(&pop_cd, 0, sizeof(pop_cd));
        pop_cd.size = (uint32_t)sizeof(pop_cd);
        pop_cd.name = "PrEPopupContentWidget";
        pop_cd.base = "Panel";
        pop_cd.callbacks = &pop_cb;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &pop_cd, &pop_cid) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, pop_cid, &pop_content) == LNV_OK);
        pd = lnv_popup_desc_default();
        pd.content = pop_content;
        pd.anchor = root;
        LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
        memset(&g_prE_pop_guard, 0, sizeof(g_prE_pop_guard));
        g_prE_pop_guard.grow_nodes = true;
        g_prE_pop_guard.target = pop_content;
        lnv_ui_close_popup(ui, pop_content);
        LNV_CHECK(g_prE_pop_guard.fired);
        LNV_CHECK(!lnv_node_is_valid(ui, pop_content));
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats end_st;
        lnv_tracking_allocator_stats(&ta, &end_st);
        LNV_CHECK_EQ_U64(end_st.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&ta);
}

/* ---- PR I regression tests (36#7, 36#10, 36#13, 36#14, 36#15, 36#16) ------------------------- */

typedef struct PrIOomAlloc_ {
    LnvTrackingAllocator ta;
    LnvAllocator iface;
    int64_t fail_after; /* <0 disabled, 0 fail next */
} PrIOomAlloc_;

static void *prI_alloc_(void *u, size_t sz, size_t al)
{
    PrIOomAlloc_ *a = (PrIOomAlloc_ *)u;
    if (a->fail_after == 0) return NULL;
    if (a->fail_after > 0) --a->fail_after;
    return a->ta.iface.alloc(a->ta.iface.user, sz, al);
}
static void *prI_realloc_(void *u, void *p, size_t osz, size_t nsz, size_t al)
{
    PrIOomAlloc_ *a = (PrIOomAlloc_ *)u;
    if (a->fail_after == 0) return NULL;
    if (a->fail_after > 0) --a->fail_after;
    return a->ta.iface.realloc(a->ta.iface.user, p, osz, nsz, al);
}
static void prI_free_(void *u, void *p, size_t sz, size_t al)
{
    PrIOomAlloc_ *a = (PrIOomAlloc_ *)u;
    a->ta.iface.free(a->ta.iface.user, p, sz, al);
}

typedef struct PrILiveCap_ {
    uint32_t count;
    char msg[2048];
    LnvSemanticId ids[8];
    bool had_null[8];
    char texts[8][128];
} PrILiveCap_;

static void prI_live_obs_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    PrILiveCap_ *c = (PrILiveCap_ *)user;
    uint32_t i;
    (void)ui;
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_LIVE_REGION && c->count < 8u) {
            uint32_t k = c->count++;
            c->ids[k] = events[i].id;
            c->had_null[k] = (events[i].announcement == NULL);
            if (events[i].announcement != NULL) {
                (void)snprintf(c->msg, sizeof(c->msg), "%s", events[i].announcement);
                (void)snprintf(c->texts[k], sizeof(c->texts[k]), "%s", events[i].announcement);
            } else {
                c->texts[k][0] = '\0';
            }
        }
    }
}

static LnvResult prI_ro_slider_sem_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LNV_UNUSED(self); LNV_UNUSED(sub_id);
    io_info->base.states |= LNV_SEM_STATE_READ_ONLY;
    return LNV_OK;
}

static LnvResult prI_pwd_with_val_sem_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LNV_UNUSED(self); LNV_UNUSED(sub_id);
    io_info->flags |= LNV_SEM_FLAG_IS_PASSWORD;
    io_info->base.value_text = "a\xE4\xB8\xAD"; /* "a中" = 4 bytes */
    return LNV_OK;
}

static void test_prI_readonly_text_area_live_utf8_password_oom(void)
{
    PrIOomAlloc_ oa;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, outer, inner, tf, sl, ta, pw, live_a, live_b;
    LnvValue v;
    SemEvLog log;
    PrILiveCap_ lcap;
    LnvRect rects[2];
    uint32_t total = 0u, sb = 0u, eb = 0u, off = 0u;
    size_t slen, i;
    char zh_long[1200];

    memset(&oa, 0, sizeof(oa));
    oa.fail_after = -1;
    LNV_REQUIRE(lnv_tracking_allocator_init(&oa.ta, NULL) == LNV_OK);
    oa.iface = lnv_allocator_init();
    oa.iface.user = &oa;
    oa.iface.alloc = prI_alloc_;
    oa.iface.realloc = prI_realloc_;
    oa.iface.free = prI_free_;
    cd.allocator = &oa.iface;
    cd.flags &= ~LNV_CONTEXT_TRACK_ALLOCATIONS;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
    root = lnv_ui_root(ui);

    /* Mandatory two nested containers with non-zero offsets. */
    {
        LnvValue pv;
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &outer) == LNV_OK);
        pv.u.thickness = lnv_thickness(40.0f, 30.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(ui, outer, LNV_PROP_PADDING, &pv));
        LNV_CHECK_OK(lnv_node_set_length(ui, outer, LNV_PROP_WIDTH, lnv_length_dp(360.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, outer, LNV_PROP_HEIGHT, lnv_length_dp(260.0f)));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &inner) == LNV_OK);
        pv.u.thickness = lnv_thickness(60.0f, 50.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(ui, inner, LNV_PROP_PADDING, &pv));
        LNV_CHECK_OK(lnv_node_set_length(ui, inner, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, inner, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_append(ui, root, outer));
        LNV_CHECK_OK(lnv_node_append(ui, outer, inner));
    }

    /* 36#7: Read-only TextField rejects SET_VALUE; read-only Slider rejects SET_VALUE/INC/DEC. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "locked"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, tf, LNV_PROP_READ_ONLY, true));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, inner, tf));

    {
        static LnvWidgetCallbacks ro_sl_cb;
        LnvWidgetClassDesc sl_cd;
        LnvWidgetClassId sl_cid = 0u;
        memset(&ro_sl_cb, 0, sizeof(ro_sl_cb));
        ro_sl_cb.size = (uint32_t)sizeof(LnvWidgetCallbacks);
        ro_sl_cb.semantic_info = prI_ro_slider_sem_;
        memset(&sl_cd, 0, sizeof(sl_cd));
        sl_cd.size = (uint32_t)sizeof(sl_cd);
        sl_cd.name = "PrIRoSlider";
        sl_cd.base = "Slider";
        sl_cd.semantic_role = LNV_ROLE_SLIDER;
        sl_cd.callbacks = &ro_sl_cb;
        sl_cd.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &sl_cd, &sl_cid) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, sl_cid, &sl) == LNV_OK);
    }
    LNV_CHECK_OK(lnv_node_set_float(ui, sl, LNV_PROP_MIN, 0.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, sl, LNV_PROP_MAX, 10.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, sl, LNV_PROP_VALUE, 5.0f));
    LNV_CHECK_OK(lnv_node_append(ui, inner, sl));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, inner, ta));

    {
        static LnvWidgetCallbacks pw_cb;
        LnvPropertyDesc pw_prop;
        LnvWidgetClassDesc pw_cd;
        LnvWidgetClassId pw_cid = 0u;
        memset(&pw_cb, 0, sizeof(pw_cb));
        pw_cb.size = (uint32_t)sizeof(LnvWidgetCallbacks);
        pw_cb.semantic_info = prI_pwd_with_val_sem_;
        memset(&pw_cd, 0, sizeof(pw_cd));
        pw_cd.size = (uint32_t)sizeof(pw_cd);
        pw_cd.name = "PrIPwdWithVal";
        pw_cd.semantic_role = LNV_ROLE_TEXT_FIELD;
        pw_cd.callbacks = &pw_cb;
        memset(&pw_prop, 0, sizeof(pw_prop));
        pw_prop.name = "password";
        pw_prop.type = LNV_VALUE_BOOL;
        pw_cd.properties = &pw_prop;
        pw_cd.property_count = 1u;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &pw_cd, &pw_cid) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, pw_cid, &pw) == LNV_OK);
    }
    LNV_CHECK_OK(lnv_node_set_bool(ui, pw, LNV_PROP_PASSWORD, true));
    LNV_CHECK_OK(lnv_node_set_length(ui, pw, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pw, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, inner, pw));

    semex_step(ui, 400.0f, 300.0f, 16000000LL);

    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = "changed";
    v.u.str.len = 7u;
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(tf), LNV_SEM_ACTION_SET_VALUE, &v),
                     LNV_ERR_PRECONDITION);
    LNV_CHECK(strcmp(lnv_node_get_string(ui, tf, LNV_PROP_TEXT, NULL), "locked") == 0);

    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = 9.0f;
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(sl), LNV_SEM_ACTION_SET_VALUE, &v),
                     LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(sl), LNV_SEM_ACTION_INCREMENT, NULL),
                     LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(sl), LNV_SEM_ACTION_DECREMENT, NULL),
                     LNV_ERR_PRECONDITION);

    /* 36#10: NaN / Inf hit-test returns LNV_ERR_INVALID_ARGUMENT (no UB). */
    LNV_CHECK_OK(lnv_node_set_bool(ui, tf, LNV_PROP_READ_ONLY, false));
    LNV_CHECK_EQ_INT(lnv_ui_semantic_text_hit_test(ui, lnv_semantic_id_node(tf), lnv_vec2((float)NAN, 85.0f), &off),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_text_hit_test(ui, lnv_semantic_id_node(tf), lnv_vec2(105.0f, (float)INFINITY), &off),
                     LNV_ERR_INVALID_ARGUMENT);

    /* 36#15: Password field hides rects when HIDDEN and accepts <= total_len byte offsets (no UTF-8 probe). */
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(ui, lnv_semantic_id_node(pw), 0u, 2u, &sb, &eb));
    LNV_CHECK_EQ_U64(sb, 0u);
    LNV_CHECK_EQ_U64(eb, 4u);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(ui, lnv_semantic_id_node(pw), 2u, 4u, rects, 2u, &total));
    LNV_CHECK_EQ_U64(total, 1u);
    LNV_CHECK_OK(lnv_node_set_enum(ui, pw, LNV_PROP_VISIBILITY, 1u /* hidden */));
    semex_step(ui, 400.0f, 300.0f, 32000000LL);
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(ui, lnv_semantic_id_node(pw), 0u, 4u, rects, 2u, &total));
    LNV_CHECK_EQ_U64(total, 0u);

    /* 36#13: TextArea LNV_PROP_TEXT emits VALUE_CHANGED, not NAME_CHANGED. */
    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, semex_observer, &log));
    LNV_CHECK_OK(lnv_node_set_string(ui, ta, LNV_PROP_TEXT, "hello"));
    semex_step(ui, 400.0f, 300.0f, 48000000LL);
    LNV_CHECK(log.value_cnt > 0u);
    LNV_CHECK_EQ_U64(log.name_cnt, 0u);

    /* 36#14: Live region truncation preserves valid UTF-8 codepoint boundary. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &live_a) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, live_a, LNV_PROP_ACCESSIBLE_LIVE_REGION, LNV_LIVE_POLITE));
    LNV_CHECK_OK(lnv_node_append(ui, inner, live_a));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &live_b) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, live_b, LNV_PROP_ACCESSIBLE_LIVE_REGION, LNV_LIVE_POLITE));
    LNV_CHECK_OK(lnv_node_append(ui, inner, live_b));
    memset(&lcap, 0, sizeof(lcap));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, prI_live_obs_, &lcap));
    for (i = 0u; i < 350u; ++i) {
        memcpy(zh_long + i * 3u, "\xE4\xB8\xAD", 3u);
    }
    zh_long[350u * 3u] = '\0';
    lnv_uisem_notify_live_(ui, lnv_semantic_id_node(live_a), LNV_LIVE_POLITE, zh_long, 350u * 3u);
    semex_step(ui, 400.0f, 300.0f, 64000000LL);
    LNV_CHECK_EQ_U64(lcap.count, 1u);
    slen = strlen(lcap.msg);
    LNV_CHECK(slen > 0u && slen <= LNV_UI_MAX_ANNOUNCE_BYTES);
    LNV_CHECK_EQ_U64(slen % 3u, 0u); /* 341 * 3 = 1023 bytes, no split 3-byte char */

    /* 36#16: Updating existing LIVE_REGION across compaction + OOM must NOT dangle into live_b's text. */
    memset(&lcap, 0, sizeof(lcap));
    lnv_uisem_notify_live_(ui, lnv_semantic_id_node(live_a), LNV_LIVE_POLITE, "AAAA", 4u);
    lnv_uisem_notify_live_(ui, lnv_semantic_id_node(live_b), LNV_LIVE_POLITE, "BBBB", 4u);
    LNV_REQUIRE(ui->sem_events.count == 2u);
    {
        /* Inject real OOM on realloc when live_a grows past sem_str_buf capacity:
         * ev_a must clear its old str_offset/str_len before attempting compact/copy! */
        LnvUiSemEv_ *ev_b = LNV_VEC_AT(&ui->sem_events, LnvUiSemEv_, 1u);
        LnvUiSemEv_ *ev_a = LNV_VEC_AT(&ui->sem_events, LnvUiSemEv_, 0u);
        char larger[512];
        size_t need = 500u;
        memset(larger, 'X', need);
        larger[need] = '\0';
        ev_b->str_offset = 10u;
        ((char *)ui->sem_str_buf.data)[10] = 'B';
        ((char *)ui->sem_str_buf.data)[11] = 'B';
        ((char *)ui->sem_str_buf.data)[12] = 'B';
        ((char *)ui->sem_str_buf.data)[13] = 'B';
        ((char *)ui->sem_str_buf.data)[14] = '\0';
        ev_b->str_len = 4u;
        /* Set count right below capacity so appending 500 bytes is guaranteed to call realloc. */
        if (ui->sem_str_buf.capacity > 15u && ui->sem_str_buf.capacity - 15u < need) {
            ui->sem_str_buf.count = 15u;
        } else if (ui->sem_str_buf.capacity > 100u) {
            ui->sem_str_buf.count = ui->sem_str_buf.capacity - 64u;
        } else {
            ui->sem_str_buf.count = 15u;
        }
        LNV_CHECK(ev_a->str_offset == 0u);
        oa.fail_after = 0;
        lnv_uisem_notify_live_(ui, lnv_semantic_id_node(live_a), LNV_LIVE_POLITE, larger, need);
        oa.fail_after = -1;
        LNV_CHECK_EQ_U64(ev_a->str_offset, UINT32_MAX);
        LNV_CHECK_EQ_U64(ev_a->str_len, 0u);
    }
    semex_step(ui, 400.0f, 300.0f, 80000000LL);
    LNV_CHECK_EQ_U64(lcap.count, 2u);
    LNV_CHECK(lcap.had_null[0]);
    LNV_CHECK(strcmp(lcap.texts[1], "BBBB") == 0);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats end_st;
        lnv_tracking_allocator_stats(&oa.ta, &end_st);
        LNV_CHECK_EQ_U64(end_st.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&oa.ta);
}

typedef struct SemHandleObs_ {
    uint32_t names;
    uint32_t stale;
    uint32_t structure;
} SemHandleObs_;

static void sem_handle_obs_cb_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    SemHandleObs_ *c = (SemHandleObs_ *)user;
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_NAME_CHANGED) {
            LnvSemanticInfo info = lnv_semantic_info_init();
            c->names++;
            if (lnv_ui_semantic_info(ui, events[i].id, &info) == LNV_ERR_STALE_HANDLE) c->stale++;
        } else if (events[i].kind == LNV_SEM_EVENT_STRUCTURE_CHANGED) {
            c->structure++;
        }
    }
}

static void test_string_overrides_valid_handle(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode spin = {0u};
    LnvUiStringEntry e;
    SemHandleObs_ c;

    memset(&c, 0, sizeof(c));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                        LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SPIN_BOX, &spin) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), spin));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, sem_handle_obs_cb_, &c));
    semex_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    memset(&c, 0, sizeof(c));
    memset(&e, 0, sizeof(e));
    e.id = LNV_UI_STR_SPIN_INCREMENT;
    e.utf8 = "Mehr";
    LNV_CHECK_OK(lnv_ui_set_string_overrides(ui, &e, 1u));
    semex_step(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK(c.names > 0u);
    LNV_CHECK_EQ_U64(c.stale, 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_popup_root_visibility_notifies_structure(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode in_tree = {0u}, pop = {0u};
    LnvPopupDesc pd = lnv_popup_desc_default();
    SemHandleObs_ c;
    uint32_t n_tree, n_popup;

    memset(&c, 0, sizeof(c));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                        LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &in_tree) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), in_tree));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DIALOG, &pop) == LNV_OK);
    pd.content = pop;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, sem_handle_obs_cb_, &c));
    semex_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    memset(&c, 0, sizeof(c));
    LNV_CHECK_OK(lnv_node_set_enum(ui, in_tree, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_COLLAPSED));
    semex_step(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);
    n_tree = c.structure;

    memset(&c, 0, sizeof(c));
    LNV_CHECK_OK(lnv_node_set_enum(ui, pop, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_COLLAPSED));
    semex_step(ui, 400.0f, 300.0f, 48 * LNV_NS_PER_MS);
    n_popup = c.structure;

    LNV_CHECK(n_tree > 0u);
    LNV_CHECK(n_popup > 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* RFC-0011 §11: `accessibleName` wins over the name that a control gives itself. */
static void sem_names_itself(const LnvWidgetSelf *self, LnvSemantics *io_sem)
{
    LNV_UNUSED(self);
    io_sem->name = "by the control";
}

static void test_given_name_wins(void)
{
    static LnvWidgetCallbacks cbs;
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassDesc wc;
    LnvWidgetClassId named = 0u;
    LnvNode w = { 0u };
    LnvSemantics sem;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    memset(&cbs, 0, sizeof(cbs));
    cbs.size = (uint32_t)sizeof(cbs);
    cbs.semantics = sem_names_itself;
    memset(&wc, 0, sizeof(wc));
    wc.size = (uint32_t)sizeof(wc);
    wc.name = "SemNamesItself";
    wc.base = "Control";
    wc.callbacks = &cbs;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wc, &named) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, named, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), w));
    LNV_CHECK_OK(lnv_ui_semantics(ui, w, &sem));
    LNV_CHECK(sem.name != NULL && strcmp(sem.name, "by the control") == 0);
    LNV_CHECK_OK(lnv_node_set_string(ui, w, LNV_PROP_ACCESSIBLE_NAME, "by the application"));
    LNV_CHECK_OK(lnv_ui_semantics(ui, w, &sem));
    LNV_CHECK(sem.name != NULL && strcmp(sem.name, "by the application") == 0);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* The container of a control goes while the control is asked: at once, or because something else goes that holds it (`fini` of that
 * one runs when the question is through). The strings of the answer would be gone with it. */
static LnvNode g_sem_held;
static void sem_holder_fini(const LnvWidgetSelf *self)
{
    if (g_sem_held.id != 0u) lnv_node_destroy(self->ui, g_sem_held);
    g_sem_held.id = 0u;
}

static void test_reentry_semantics_destroy_around(void)
{
    static LnvWidgetCallbacks cbs, holds, plain_cbs;
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassDesc wc;
    LnvWidgetClassId plain = 0u, extended = 0u, holder = 0u;
    int how;
    memset(&g_sem_reentry, 0, sizeof(g_sem_reentry));
    memset(&g_sem_ia_reentry, 0, sizeof(g_sem_ia_reentry));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    memset(&plain_cbs, 0, sizeof(plain_cbs));
    plain_cbs.size = (uint32_t)sizeof(plain_cbs);
    plain_cbs.semantics = sem_reentry_cb;
    memset(&wc, 0, sizeof(wc));
    wc.size = (uint32_t)sizeof(wc);
    wc.name = "SemAroundWidget";
    wc.base = "Control";
    wc.content = LNV_CONTENT_SINGLE;
    wc.callbacks = &plain_cbs;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wc, &plain) == LNV_OK);
    memset(&cbs, 0, sizeof(cbs));
    cbs.size = (uint32_t)sizeof(cbs);
    cbs.semantic_virtual_children = sem_ia_virtual_children;
    cbs.semantic_info = sem_ia_info;
    wc.name = "SemInfoAroundWidget";
    wc.callbacks = &cbs;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wc, &extended) == LNV_OK);
    memset(&holds, 0, sizeof(holds));
    holds.size = (uint32_t)sizeof(holds);
    holds.fini = sem_holder_fini;
    wc.name = "SemHolder";
    wc.callbacks = &holds;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wc, &holder) == LNV_OK);
    for (how = 0; how < 12; ++how) {
        const int what = how % 6;
        LnvNode box, w, in, other, gone;
        LnvRect at;
        LnvSemantics sem;
        LnvSemanticInfo info = lnv_semantic_info_init();
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, what < 4 ? plain : extended, &w) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &in) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, holder, &other) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, w, LNV_PROP_ACCESSIBLE_NAME, "A name that is long enough to have memory of its own"));
        LNV_CHECK_OK(lnv_node_set_length(ui, w, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, w, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
        if (what == 3) LNV_CHECK_OK(lnv_node_append(ui, w, in));
        LNV_CHECK_OK(lnv_node_append(ui, box, w));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), other));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), box));
        semex_step(ui, 400.0f, 300.0f, 16000000LL * (how + 1));
        at = lnv_node_window_bounds(ui, w);
        gone = how < 6 ? box : other;
        g_sem_held.id = how < 6 ? 0u : box.id;
        if (what < 4) g_sem_reentry.destroy = gone;
        else g_sem_ia_reentry.instead = gone;
        g_sem_ia_reentry.destroy_in_info_real = what == 4;
        g_sem_ia_reentry.destroy_in_info_virtual = what == 5;
        switch (what) {
        case 0: LNV_CHECK_EQ_INT(lnv_ui_semantics(ui, w, &sem), LNV_ERR_STALE_HANDLE); break;
        case 1: LNV_CHECK_EQ_INT(lnv_ui_semantic_info(ui, lnv_semantic_id_node(w), &info), LNV_ERR_STALE_HANDLE); break;
        case 2:
            LNV_CHECK_EQ_U64(lnv_ui_semantic_hit_test(ui, lnv_vec2(at.x + at.w * 0.5f, at.y + at.h * 0.5f)).node.id, 0u);
            break;
        case 3: LNV_CHECK_EQ_U64(lnv_ui_semantic_parent(ui, lnv_semantic_id_node(in)).node.id, 0u); break;
        default:
            LNV_CHECK_EQ_INT(lnv_ui_semantic_info(ui, what == 4 ? lnv_semantic_id_node(w) : lnv_semantic_id_virtual(w, 1u), &info),
                             LNV_ERR_STALE_HANDLE);
            LNV_CHECK(info.base.name == NULL);
            break;
        }
        LNV_CHECK(!lnv_node_is_valid(ui, w) && !lnv_node_is_valid(ui, box));
        LNV_CHECK(g_sem_reentry.destroy.id == 0u && !g_sem_ia_reentry.destroy_in_info_real && !g_sem_ia_reentry.destroy_in_info_virtual);
        LNV_CHECK_EQ_U64(ui->deferred_destroys.count, 0u);
        g_sem_reentry.destroy.id = 0u;
        g_sem_held.id = 0u;
        lnv_node_destroy(ui, box);
        lnv_node_destroy(ui, other);
        if (what != 3) lnv_node_destroy(ui, in);
    }
    memset(&g_sem_ia_reentry, 0, sizeof(g_sem_ia_reentry));
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* A control sets its own strings while it is asked. */
static void sem_sets_strings(const LnvWidgetSelf *self, LnvSemantics *io_sem)
{
    LNV_UNUSED(io_sem);
    if (!g_sem_reentry.destroy_self) return;
    g_sem_reentry.destroy_self = false;
    LNV_CHECK_OK(lnv_node_set_string(self->ui, self->node, LNV_PROP_TEXT, "The new text, which is long enough to have memory of its own"));
    LNV_CHECK_OK(lnv_node_set_string(self->ui, self->node, LNV_PROP_ACCESSIBLE_DESCRIPTION, "The new description, and it is just as long as the text"));
}
static LnvResult sem_info_sets_strings(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *out_info)
{
    LNV_UNUSED(sub_id);
    if (out_info->base.name != NULL) g_sem_reentry.calls++;
    sem_sets_strings(self, &out_info->base);
    return LNV_OK;
}

static void test_reentry_semantics_sets_strings(void)
{
    static LnvWidgetCallbacks cbs;
    static const uint32_t roles[] = { LNV_ROLE_BUTTON, LNV_ROLE_TEXT_FIELD };
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    int how;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    for (how = 0; how < 4; ++how) {
        const bool field = (how & 1) != 0;
        char name[32];
        LnvWidgetClassDesc wc;
        LnvWidgetClassId cid = 0u;
        LnvSemanticInfo info = lnv_semantic_info_init();
        LnvNode w;
        memset(&g_sem_reentry, 0, sizeof(g_sem_reentry));
        memset(&cbs, 0, sizeof(cbs));
        cbs.size = (uint32_t)sizeof(cbs);
        if (how < 2) cbs.semantics = sem_sets_strings;
        else cbs.semantic_info = sem_info_sets_strings;
        memset(&wc, 0, sizeof(wc));
        wc.size = (uint32_t)sizeof(wc);
        snprintf(name, sizeof(name), "SemSetsStrings%d", how);
        wc.name = name;
        wc.base = "Text";
        wc.semantic_role = roles[field ? 1 : 0];
        wc.callbacks = &cbs;
        wc.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &wc, &cid) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, cid, &w) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), w));
        LNV_CHECK_OK(lnv_node_set_string(ui, w, LNV_PROP_TEXT, "The old text, which is long enough to have memory of its own"));
        LNV_CHECK_OK(lnv_node_set_string(ui, w, LNV_PROP_ACCESSIBLE_DESCRIPTION, "The old description, and it is just as long as the text"));
        g_sem_reentry.destroy_self = true;
        LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(w), &info));
        LNV_CHECK(!g_sem_reentry.destroy_self);
        LNV_REQUIRE((field ? info.base.value_text : info.base.name) != NULL && info.base.description != NULL);
        LNV_CHECK(strncmp(field ? info.base.value_text : info.base.name, "The new text", 12u) == 0);
        LNV_CHECK(strncmp(info.base.description, "The new description", 19u) == 0);
        lnv_node_destroy(ui, w);
    }
    memset(&g_sem_reentry, 0, sizeof(g_sem_reentry));
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

typedef struct AnnFloodCtx_ {
    LnvNode nodes[10];
    bool done;
    size_t calls;
    bool matched_hello;
} AnnFloodCtx_;

static void ann_flood_obs_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    AnnFloodCtx_ *c = (AnnFloodCtx_ *)user;
    static char text[LNV_UI_MAX_ANNOUNCE_BYTES + 1u];
    uint32_t i, r;
    for (i = 0u; i < count; ++i) {
        if (c->done || events[i].kind != LNV_SEM_EVENT_LIVE_REGION || events[i].announcement == NULL) continue;
        c->done = true;
        memset(text, 'x', sizeof(text));
        for (r = 1u; r <= 1024u; ++r) {
            uint32_t k;
            uint32_t len = r <= LNV_UI_MAX_ANNOUNCE_BYTES ? r : LNV_UI_MAX_ANNOUNCE_BYTES;
            text[len] = '\0';
            for (k = 0u; k < 10u; ++k) {
                LNV_CHECK_OK(lnv_ui_semantic_announce(ui, lnv_semantic_id_node(c->nodes[k]), LNV_LIVE_POLITE, text));
                c->calls++;
            }
            text[len] = 'x';
        }
        c->matched_hello = (strcmp(events[i].announcement, "hello") == 0);
    }
}

static void test_observer_announce_flood_safe(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    AnnFloodCtx_ c;
    uint32_t i;

    memset(&c, 0, sizeof(c));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    for (i = 0u; i < 10u; ++i) {
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &c.nodes[i]) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), c.nodes[i]));
    }
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, ann_flood_obs_, &c));
    semex_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_semantic_announce(ui, lnv_semantic_id_node(c.nodes[0]), LNV_LIVE_POLITE, "hello"));
    semex_step(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK(c.done);
    LNV_CHECK(c.matched_hello);
    LNV_CHECK_EQ_U64(c.calls, 10240u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static LnvResult sm_create_focus_row(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_BUTTON, out_node);
}

static void ki2081_destroy_target_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvNode *target = (LnvNode *)user;
    LNV_UNUSED(ev);
    if (target->id != 0u) {
        LnvNode n = *target;
        target->id = 0u;
        lnv_node_destroy(ui, n);
    }
}

/* KI-2081: semantic LNV_SEM_ACTION_FOCUS must return LNV_ERR_STALE_HANDLE when FOCUS_LOST or FOCUS_GAINED destroys the node. */
static void test_focus_action_destroyed_returns_stale(void)
{
    static const LnvListModelVtbl k_vtbl = {
        (uint32_t)sizeof(LnvListModelVtbl), sm_count, NULL, NULL, NULL, sm_sub, sm_unsub
    };
    SemMillionModel model;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, lv = {0u}, btn = {0u}, kill_target = {0u};
    LnvSemanticId kids[8];
    uint32_t n_kids;

    model.base.vtbl = &k_vtbl;
    model.count = 4u;
    del.create_item = sm_create_focus_row;
    del.bind_item = sm_bind_item;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);
    root = lnv_ui_root(ui);

    /* Case 1: ListView focused; FOCUS on a focusable row destroys ListView in FOCUS_LOST. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 30.0f));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &model.base));
    LNV_CHECK_OK(lnv_node_append(ui, root, lv));
    semex_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    n_kids = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(lv), kids, 8u);
    LNV_REQUIRE(n_kids >= 1u);
    LNV_CHECK_OK(lnv_node_focus(ui, lv, LNV_FOCUS_PROGRAM));
    kill_target = lv;
    LNV_CHECK_OK(lnv_node_on(ui, lv, LNV_UI_EVENT_FOCUS_LOST, 0u, ki2081_destroy_target_, &kill_target, NULL));
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(ui, kids[0], LNV_SEM_ACTION_FOCUS, NULL), LNV_ERR_STALE_HANDLE);
    LNV_CHECK(!lnv_node_is_valid(ui, lv));

    /* Case 2: FOCUS_GAINED destroys the node being focused. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, btn));
    semex_step(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);
    kill_target = btn;
    LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_FOCUS_GAINED, 0u, ki2081_destroy_target_, &kill_target, NULL));
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(btn), LNV_SEM_ACTION_FOCUS, NULL),
                     LNV_ERR_STALE_HANDLE);
    LNV_CHECK(!lnv_node_is_valid(ui, btn));

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* KI-351: LNV_SEM_FLAG_CHECKABLE on ToolBar, overflow menu, MenuItem (prop/command/MenuBar), and custom widgets. */
static void ki351_cmd_toggle_(LnvUi *ui, LnvCommand cmd, void *user)
{
    bool *state = (bool *)user;
    if (state != NULL) {
        *state = !(*state);
        (void)lnv_ui_command_set_checked(ui, cmd, *state);
    }
}

static LnvResult ki351_custom_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LNV_UNUSED(self);
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    io_info->base.role = LNV_ROLE_BUTTON;
    io_info->base.name = "Custom Toggle";
    io_info->flags |= LNV_SEM_FLAG_CHECKABLE;
    return LNV_OK;
}

static void test_checkable_flag(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, tb, menu, mi_plain, mi_prop, mi_cmd, custom_btn, cb, sw;
    LnvCommand c_save = {0u}, c_wrap = {0u}, c_over = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc tbi[3];
    bool wrap_on = false, over_on = false;
    LnvSemanticId kids[16];
    uint32_t nkids, i;
    bool saw_save = false, saw_wrap = false, saw_more = false;
    LnvSemanticInfo info;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    root = lnv_ui_root(ui);

    cd = lnv_command_desc_default();
    cd.name = "ki351.save";
    cd.label = "Save";
    cd.execute = ki351_cmd_toggle_;
    LNV_REQUIRE(lnv_ui_command_create(ui, &cd, &c_save) == LNV_OK);

    cd = lnv_command_desc_default();
    cd.name = "ki351.wrap";
    cd.label = "Word Wrap";
    cd.checkable = true;
    cd.checked = false;
    cd.execute = ki351_cmd_toggle_;
    cd.user = &wrap_on;
    LNV_REQUIRE(lnv_ui_command_create(ui, &cd, &c_wrap) == LNV_OK);

    cd = lnv_command_desc_default();
    cd.name = "ki351.over";
    cd.label = "Hidden Option";
    cd.checkable = true;
    cd.checked = false;
    cd.execute = ki351_cmd_toggle_;
    cd.user = &over_on;
    LNV_REQUIRE(lnv_ui_command_create(ui, &cd, &c_over) == LNV_OK);

    /* ToolBar narrow enough so the 3rd command overflows into the overflow menu. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tb, LNV_PROP_WIDTH, lnv_length_dp(190.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, root, tb));
    tbi[0] = lnv_tool_bar_item_desc_default();
    tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND;
    tbi[0].command_name = "ki351.save";
    tbi[1] = lnv_tool_bar_item_desc_default();
    tbi[1].kind = LNV_TOOLBAR_ITEM_COMMAND;
    tbi[1].command_name = "ki351.wrap";
    tbi[2] = lnv_tool_bar_item_desc_default();
    tbi[2].kind = LNV_TOOLBAR_ITEM_COMMAND;
    tbi[2].command_name = "ki351.over";
    LNV_CHECK_OK(lnv_tool_bar_set_items(ui, tb, tbi, 3u));

    /* Standalone Menu with plain, LNV_PROP_CHECKABLE, and checkable LNV_PROP_COMMAND MenuItems. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU, &menu) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi_plain) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, mi_plain, LNV_PROP_TEXT, "Plain"));
    LNV_CHECK_OK(lnv_node_append(ui, menu, mi_plain));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi_prop) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, mi_prop, LNV_PROP_TEXT, "Grid"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, mi_prop, LNV_PROP_CHECKABLE, true));
    LNV_CHECK_OK(lnv_node_append(ui, menu, mi_prop));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi_cmd) == LNV_OK);
    {
        LnvValue cv;
        memset(&cv, 0, sizeof(cv));
        cv.type = LNV_VALUE_COMMAND;
        cv.u.command = c_wrap;
        LNV_CHECK_OK(lnv_node_set(ui, mi_cmd, LNV_PROP_COMMAND, &cv));
    }
    LNV_CHECK_OK(lnv_node_append(ui, menu, mi_cmd));

    /* Custom widget setting LNV_SEM_FLAG_CHECKABLE. */
    {
        static LnvWidgetCallbacks cb_tbl;
        LnvWidgetClassDesc wcd;
        LnvWidgetClassId cid = 0u;
        memset(&cb_tbl, 0, sizeof(cb_tbl));
        cb_tbl.size = (uint32_t)sizeof(cb_tbl);
        cb_tbl.semantic_info = ki351_custom_sem_info_;
        memset(&wcd, 0, sizeof(wcd));
        wcd.size = (uint32_t)sizeof(wcd);
        wcd.name = "Ki351ToggleBtn";
        wcd.semantic_role = LNV_ROLE_BUTTON;
        wcd.callbacks = &cb_tbl;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &wcd, &cid) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, cid, &custom_btn) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, root, custom_btn));
    }

    /* CheckBox and Switch need not set LNV_SEM_FLAG_CHECKABLE. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &cb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, cb));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SWITCH, &sw) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, sw));

    semex_step(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    /* ToolBar virtual children: Save not checkable, Word Wrap checkable even while unchecked. */
    nkids = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(tb), kids, 16u);
    LNV_REQUIRE(nkids >= 3u);
    for (i = 0u; i < nkids; ++i) {
        info = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(ui, kids[i], &info));
        if (info.base.name != NULL && strcmp(info.base.name, "Save") == 0) {
            saw_save = true;
            LNV_CHECK((info.flags & LNV_SEM_FLAG_CHECKABLE) == 0u);
        } else if (info.base.name != NULL && strcmp(info.base.name, "Word Wrap") == 0) {
            saw_wrap = true;
            LNV_CHECK((info.flags & LNV_SEM_FLAG_CHECKABLE) != 0u);
            LNV_CHECK((info.base.states & LNV_SEM_STATE_CHECKED) == 0u);
        } else if (kids[i].sub_id == LNV_TOOLBAR_MAX_ITEMS + 1u) {
            saw_more = true;
            LNV_CHECK((info.flags & LNV_SEM_FLAG_CHECKABLE) == 0u);
            /* Open overflow menu and verify the overflowed checkable item carries LNV_SEM_FLAG_CHECKABLE. */
            LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, kids[i], LNV_SEM_ACTION_CLICK, NULL));
        }
    }
    LNV_CHECK(saw_save && saw_wrap && saw_more);

    /* Find overflow menu popup under root semantic children. */
    {
        LnvSemanticId rkids[16], mkids[8];
        uint32_t nr = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(root), rkids, 16u);
        bool saw_over_item = false;
        for (i = 0u; i < nr; ++i) {
            info = lnv_semantic_info_init();
            if (lnv_ui_semantic_info(ui, rkids[i], &info) == LNV_OK && info.base.role == LNV_ROLE_MENU) {
                uint32_t nm = lnv_ui_semantic_children_ex(ui, rkids[i], mkids, 8u);
                uint32_t j;
                for (j = 0u; j < nm; ++j) {
                    LnvSemanticInfo minfo = lnv_semantic_info_init();
                    LNV_CHECK_OK(lnv_ui_semantic_info(ui, mkids[j], &minfo));
                    if (minfo.base.name != NULL && strcmp(minfo.base.name, "Hidden Option") == 0) {
                        saw_over_item = true;
                        LNV_CHECK((minfo.flags & LNV_SEM_FLAG_CHECKABLE) != 0u);
                        LNV_CHECK((minfo.base.states & LNV_SEM_STATE_CHECKED) == 0u);
                    }
                }
            }
        }
        LNV_CHECK(saw_over_item);
    }

    /* Standalone MenuItems */
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(mi_plain), &info));
    LNV_CHECK((info.flags & LNV_SEM_FLAG_CHECKABLE) == 0u);

    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(mi_prop), &info));
    LNV_CHECK((info.flags & LNV_SEM_FLAG_CHECKABLE) != 0u);
    LNV_CHECK((info.base.states & LNV_SEM_STATE_CHECKED) == 0u);

    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(mi_cmd), &info));
    LNV_CHECK((info.flags & LNV_SEM_FLAG_CHECKABLE) != 0u);
    LNV_CHECK((info.base.states & LNV_SEM_STATE_CHECKED) == 0u);

    /* Custom widget preserves LNV_SEM_FLAG_CHECKABLE */
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(custom_btn), &info));
    LNV_CHECK((info.flags & LNV_SEM_FLAG_CHECKABLE) != 0u);

    /* CheckBox and Switch need not set LNV_SEM_FLAG_CHECKABLE */
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(cb), &info));
    LNV_CHECK((info.flags & LNV_SEM_FLAG_CHECKABLE) == 0u);
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(sw), &info));
    LNV_CHECK((info.flags & LNV_SEM_FLAG_CHECKABLE) == 0u);

    lnv_node_destroy(ui, menu);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void *sem_poison_alloc_(void *user, size_t size, size_t align)
{
    const LnvAllocator *base = (const LnvAllocator *)user;
    return base->alloc(base->user, size, align);
}

static void *sem_poison_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    const LnvAllocator *base = (const LnvAllocator *)user;
    void *p = base->alloc(base->user, new_size, align);
    if (p == NULL) return NULL;
    if (ptr != NULL) {
        memcpy(p, ptr, old_size < new_size ? old_size : new_size);
        memset(ptr, 0xDD, old_size);
        base->free(base->user, ptr, old_size, align);
    }
    return p;
}

static void sem_poison_free_(void *user, void *ptr, size_t size, size_t align)
{
    const LnvAllocator *base = (const LnvAllocator *)user;
    if (ptr == NULL) return;
    if (size > 0u) memset(ptr, 0xDD, size);
    base->free(base->user, ptr, size, align);
}

typedef struct SemNewStrCap_ {
    LnvNode tf;
    bool replace;
    uint32_t calls;
    char got_new[400];
    size_t got_new_len;
} SemNewStrCap_;

static void sem_new_str_cb1_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    SemNewStrCap_ *c = (SemNewStrCap_ *)user;
    (void)ev;
    if (c->replace) {
        c->replace = false;
        (void)lnv_node_set_string(ui, c->tf, LNV_PROP_TEXT, "overwritten_by_first_listener");
    }
}

static void sem_new_str_cb2_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    SemNewStrCap_ *c = (SemNewStrCap_ *)user;
    const LnvValueChangedEventArgs *va = (const LnvValueChangedEventArgs *)ev->args;
    (void)ui;
    if (ev->type == LNV_UI_EVENT_VALUE_CHANGED && va != NULL && va->new_value.type == LNV_VALUE_STRING) {
        size_t n = va->new_value.u.str.len;
        if (n >= sizeof(c->got_new)) n = sizeof(c->got_new) - 1u;
        if (va->new_value.u.str.ptr != NULL && n > 0u) {
            memcpy(c->got_new, va->new_value.u.str.ptr, n);
        }
        c->got_new[n] = '\0';
        c->got_new_len = va->new_value.u.str.len;
        c->calls++;
    }
}

/* SET_VALUE new_value string must stay valid across VALUE_CHANGED listeners even when the first
 * listener overwrites LNV_PROP_TEXT and frees the old interned string (sibling of KI-205). */
static void test_set_value_new_string_uaf(void)
{
    LnvTrackingAllocator ta;
    LnvAllocator poison = lnv_allocator_init();
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, tf;
    SemNewStrCap_ cap;
    LnvValue nv;
    LnvAllocStats st;
    char long_new[320];
    int pass;

    LNV_REQUIRE(lnv_tracking_allocator_init(&ta, NULL) == LNV_OK);
    poison.alloc = sem_poison_alloc_;
    poison.realloc = sem_poison_realloc_;
    poison.free = sem_poison_free_;
    poison.user = &ta.iface;
    cd.allocator = &poison;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    root = lnv_ui_root(ui);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, tf));
    memset(&cap, 0, sizeof(cap));
    cap.tf = tf;
    LNV_CHECK_OK(lnv_node_on(ui, tf, LNV_UI_EVENT_VALUE_CHANGED, 0u, sem_new_str_cb1_, &cap, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, tf, LNV_UI_EVENT_VALUE_CHANGED, 0u, sem_new_str_cb2_, &cap, NULL));

    memset(long_new, 'Z', sizeof(long_new) - 1u);
    long_new[sizeof(long_new) - 1u] = '\0';

    for (pass = 0; pass < 2; ++pass) {
        const char *want = pass == 0 ? "unique_short_new_value_12345" : long_new;
        size_t want_len = strlen(want);
        LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "initial_text"));
        cap.replace = true;
        cap.calls = 0u;
        cap.got_new[0] = '\0';
        cap.got_new_len = 0u;
        memset(&nv, 0, sizeof(nv));
        nv.type = LNV_VALUE_STRING;
        nv.u.str.ptr = want;
        nv.u.str.len = want_len;
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(tf), LNV_SEM_ACTION_SET_VALUE, &nv));
        LNV_CHECK_EQ_INT((int)cap.calls, 1);
        LNV_CHECK_EQ_U64(cap.got_new_len, want_len);
        LNV_CHECK(memcmp(cap.got_new, want, want_len) == 0);
    }

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&ta, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&ta);
}

LNV_TEST_SUITE(ui_semantics_ex) = {
    {"ui.semantics.ex.split_view_virtual_splitters", test_split_view_virtual_splitters},
    {"ui.semantics.ex.tab_view_virtual_tabs", test_tab_view_virtual_tabs},
    {"ui.semantics.ex.list_view_scroll_and_rows", test_list_view_scroll_and_rows},
    {"ui.semantics.ex.widgets_extended_and_live_region", test_widgets_extended_semantics_and_live_region},
    {"ui.semantics.ex.observer_dedup_overflow_zero_alloc", test_observer_dedup_overflow_zero_alloc_and_compat},
    {"ui.semantics.ex.state_changed_bits_and_prop_diffs", test_state_changed_bits_and_prop_diffs},
    {"ui.semantics.ex.reentry_semantics_callback_destroy_and_grow", test_reentry_semantics_callback_destroy_and_grow},
    {"ui.semantics.ex.qa_destroy_many_virtual_children", test_qa_destroy_many_virtual_children},
    {"ui.semantics.ex.qa_announce_dedup_and_overflow_bounded", test_qa_announce_dedup_and_overflow_bounded},
    {"ui.semantics.ex.reentry_semantic_info_and_action_destroy", test_reentry_semantic_info_and_action_destroy},
    {"ui.semantics.ex.given_name_wins", test_given_name_wins},
    {"ui.semantics.ex.reentry_semantics_destroy_around", test_reentry_semantics_destroy_around},
    {"ui.semantics.ex.reentry_semantics_sets_strings", test_reentry_semantics_sets_strings},
    {"ui.semantics.ex.prE_set_value_old_string_password_live_and_popup",
     test_prE_set_value_old_string_password_live_and_popup},
    {"ui.semantics.ex.prI_readonly_text_area_live_utf8_password_oom",
     test_prI_readonly_text_area_live_utf8_password_oom},
    {"ui.semantics.ex.string_overrides_valid_handle", test_string_overrides_valid_handle},
    {"ui.semantics.ex.popup_root_visibility_notifies_structure", test_popup_root_visibility_notifies_structure},
    {"ui.semantics.ex.observer_announce_flood_safe", test_observer_announce_flood_safe},
    {"ui.semantics.ex.focus_action_destroyed_returns_stale", test_focus_action_destroyed_returns_stale},
    {"ui.semantics.ex.checkable_flag", test_checkable_flag},
    {"ui.semantics.ex.set_value_new_string_uaf", test_set_value_new_string_uaf},
};
LNV_TEST_SUITE_COUNT(ui_semantics_ex);
