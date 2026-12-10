/*
 * Lunivect UI - Extended semantics, virtual children, built-in widget semantic metadata,
 * and incremental semantic event observer tests (T4-A11Y-01 PR 2, RFC-0017 §2-§3).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"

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

LNV_TEST_SUITE(ui_semantics_ex) = {
    {"ui.semantics.ex.split_view_virtual_splitters", test_split_view_virtual_splitters},
    {"ui.semantics.ex.tab_view_virtual_tabs", test_tab_view_virtual_tabs},
    {"ui.semantics.ex.list_view_scroll_and_rows", test_list_view_scroll_and_rows},
    {"ui.semantics.ex.widgets_extended_and_live_region", test_widgets_extended_semantics_and_live_region},
    {"ui.semantics.ex.observer_dedup_overflow_zero_alloc", test_observer_dedup_overflow_zero_alloc_and_compat},
};
LNV_TEST_SUITE_COUNT(ui_semantics_ex);
