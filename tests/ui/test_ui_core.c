/*
 * Lunivect UI core unit tests (T2-UI-01 PR 1: node tree, property system, animation layer,
 * widget registry, zero steady-state allocations, and randomized tree property testing).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"

#include <limits.h>
#include <math.h>
#include <string.h>

/* ==== Counting allocator wrapper for steady-state zero-alloc proof =========================== */

typedef struct CountAllocState {
    uint64_t allocs;
    uint64_t reallocs;
    uint64_t frees;
    uint64_t live_bytes;
} CountAllocState;

static void *ca_alloc(void *user, size_t size, size_t align)
{
    CountAllocState *s = (CountAllocState *)user;
    void *p = lnv_alloc(lnv_default_allocator(), size, align);
    if (p != NULL) {
        s->allocs++;
        s->live_bytes += size;
    }
    return p;
}

static void *ca_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    CountAllocState *s = (CountAllocState *)user;
    void *p = lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
    if (p != NULL) {
        s->reallocs++;
        s->live_bytes = s->live_bytes - old_size + new_size;
    }
    return p;
}

static void ca_free(void *user, void *ptr, size_t size, size_t align)
{
    CountAllocState *s = (CountAllocState *)user;
    if (ptr != NULL) {
        s->frees++;
        s->live_bytes -= size;
    }
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

/* ==== Test Widget Fixtures =================================================================== */

typedef struct BoxState {
    uint32_t magic;
    uint32_t prop_changes;
    LnvPropId last_prop;
    bool destroy_self_on_change;
} BoxState;

static uint32_t g_init_calls = 0u;
static uint32_t g_fini_calls = 0u;
static bool g_fail_next_init = false;

static LnvResult box_init(const LnvWidgetSelf *self)
{
    BoxState *st = (BoxState *)self->state;
    g_init_calls++;
    if (g_fail_next_init) {
        g_fail_next_init = false;
        return LNV_ERR_IO;
    }
    st->magic = 0xB0C51234u;
    return LNV_OK;
}

static void box_fini(const LnvWidgetSelf *self)
{
    BoxState *st = (BoxState *)self->state;
    LNV_CHECK_EQ_U64(st->magic, 0xB0C51234u);
    st->magic = 0u;
    g_fini_calls++;
}

static void box_prop_changed(const LnvWidgetSelf *self, LnvPropId prop)
{
    BoxState *st = (BoxState *)self->state;
    st->prop_changes++;
    st->last_prop = prop;
    if (st->destroy_self_on_change) {
        st->destroy_self_on_change = false;
        lnv_node_destroy(self->ui, self->node);
        LNV_CHECK(!lnv_node_is_valid(self->ui, self->node));
    }
}

static LnvWidgetCallbacks g_box_cb = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    box_init, box_fini, NULL, NULL, NULL, NULL, NULL, box_prop_changed, NULL,
    NULL, NULL, NULL, NULL, NULL
};

static const char *const g_mode_vals[] = {"normal", "compact", "dense"};
static const char *const g_flag_vals[] = {"alpha", "beta", "gamma"};

static LnvResult register_test_classes(LnvUi *ui, LnvWidgetClassId *out_box, LnvWidgetClassId *out_single,
                                       LnvWidgetClassId *out_leaf)
{
    LnvPropertyDesc box_props[5];
    LnvEventDesc box_ev;
    LnvWidgetClassDesc d;
    LnvResult r;

    memset(box_props, 0, sizeof(box_props));
    box_props[0].name = "label";
    box_props[0].type = LNV_VALUE_STRING;
    box_props[0].flags = LNV_PROP_AFFECTS_MEASURE | LNV_PROP_AFFECTS_RENDER;
    box_props[0].default_value.type = LNV_VALUE_STRING;
    box_props[0].default_value.u.str.ptr = "default";
    box_props[0].default_value.u.str.len = 7u;
    box_props[0].min_value = -INFINITY;
    box_props[0].max_value = INFINITY;

    box_props[1].name = "mode";
    box_props[1].type = LNV_VALUE_ENUM;
    box_props[1].flags = LNV_PROP_AFFECTS_RENDER;
    box_props[1].default_value.type = LNV_VALUE_ENUM;
    box_props[1].default_value.u.bits = 0u;
    box_props[1].value_names = g_mode_vals;
    box_props[1].value_name_count = 3u;
    box_props[1].min_value = -INFINITY;
    box_props[1].max_value = INFINITY;

    box_props[2].name = "tagFlags";
    box_props[2].type = LNV_VALUE_FLAGS;
    box_props[2].flags = LNV_PROP_AFFECTS_RENDER;
    box_props[2].default_value.type = LNV_VALUE_FLAGS;
    box_props[2].default_value.u.bits = 1u;
    box_props[2].value_names = g_flag_vals;
    box_props[2].value_name_count = 3u;
    box_props[2].min_value = -INFINITY;
    box_props[2].max_value = INFINITY;

    box_props[3].name = "score";
    box_props[3].type = LNV_VALUE_INT32;
    box_props[3].flags = LNV_PROP_AFFECTS_RENDER;
    box_props[3].default_value.type = LNV_VALUE_INT32;
    box_props[3].default_value.u.i = 10;
    box_props[3].min_value = 0.0f;
    box_props[3].max_value = 100.0f;

    box_props[4].name = "TestBox.order";
    box_props[4].type = LNV_VALUE_INT32;
    box_props[4].flags = LNV_PROP_ATTACHED | LNV_PROP_AFFECTS_ARRANGE;
    box_props[4].default_value.type = LNV_VALUE_INT32;
    box_props[4].default_value.u.i = 0;
    box_props[4].min_value = -100.0f;
    box_props[4].max_value = 100.0f;

    box_ev.name = "onCustomPing";
    box_ev.routing = LNV_ROUTING_BUBBLE;

    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "TestBox";
    d.base = "Control";
    d.content = LNV_CONTENT_MULTIPLE;
    d.properties = box_props;
    d.property_count = 5u;
    d.events = &box_ev;
    d.event_count = 1u;
    d.semantic_role = LNV_ROLE_GROUP;
    d.focusable = true;
    d.callbacks = &g_box_cb;
    d.state_size = sizeof(BoxState);
    d.state_align = LNV_ALIGNOF(BoxState);
    r = lnv_ui_register_widget(ui, &d, out_box);
    if (r != LNV_OK) return r;

    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "TestSingle";
    d.base = "TestBox";
    d.content = LNV_CONTENT_SINGLE;
    d.semantic_role = LNV_ROLE_GROUP;
    d.state_size = sizeof(BoxState);
    d.state_align = LNV_ALIGNOF(BoxState);
    r = lnv_ui_register_widget(ui, &d, out_single);
    if (r != LNV_OK) return r;

    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "TestLeaf";
    d.base = "Control";
    d.content = LNV_CONTENT_NONE;
    d.semantic_role = LNV_ROLE_TEXT;
    r = lnv_ui_register_widget(ui, &d, out_leaf);
    return r;
}

/* ==== 1. Lifecycle, Cross-UI Handle Isolation, Thread Checks ================================= */

typedef struct ThreadCheckArg {
    LnvUi *ui;
    LnvNode root;
    LnvResult set_res;
    LnvResult post_res;
} ThreadCheckArg;

static uint32_t g_posted_count = 0u;
static uint32_t g_request_frame_calls = 0u;

static void on_request_frame(void *user)
{
    LNV_UNUSED(user);
    g_request_frame_calls++;
}

static void posted_task_fn(LnvUi *ui, void *user)
{
    uint32_t *order = (uint32_t *)user;
    LNV_CHECK(ui != NULL);
    *order = ++g_posted_count;
}

static void worker_thread_fn(void *arg)
{
    ThreadCheckArg *a = (ThreadCheckArg *)arg;
    a->set_res = lnv_node_set_float(a->ui, a->root, LNV_PROP_OPACITY, 0.5f);
    a->post_res = lnv_ui_post(a->ui, posted_task_fn, &a->set_res); /* reuse field only for non-NULL test */
}

static void test_lifecycle_and_threads(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui1 = NULL, *ui2 = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices host;
    LnvWidgetClassId box_id = 0u, single_id = 0u, leaf_id = 0u;
    LnvNode n1 = {0u};
    LnvThread *th = NULL;
    ThreadCheckArg targ;
    uint32_t t_order1 = 0u, t_order2 = 0u;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* Invalid desc flags/size rejected. */
    ud.flags = 1u;
    LNV_CHECK_EQ_INT(lnv_ui_create(ctx, &ud, &ui1), LNV_ERR_INVALID_ARGUMENT);
    ud = lnv_ui_desc_default();
    ud.size = 4u;
    LNV_CHECK_EQ_INT(lnv_ui_create(ctx, &ud, &ui1), LNV_ERR_INVALID_ARGUMENT);

    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.request_frame = on_request_frame;
    ud = lnv_ui_desc_default();
    ud.host = &host;
    g_request_frame_calls = 0u;
    g_posted_count = 0u;

    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui1) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui2) == LNV_OK);
    LNV_CHECK(lnv_ui_context(ui1) == ctx);
    LNV_CHECK(lnv_ui_anim_driver(ui1) != NULL);
    LNV_CHECK(lnv_node_is_valid(ui1, lnv_ui_root(ui1)));
    LNV_CHECK_EQ_U64(lnv_node_widget(ui1, lnv_ui_root(ui1)), LNV_WIDGET_ROOT);

    /* Cross-UI handle misuse must return STALE_HANDLE (RFC-0011 §1). */
    LNV_REQUIRE(register_test_classes(ui1, &box_id, &single_id, &leaf_id) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui1, box_id, &n1) == LNV_OK);
    LNV_CHECK(!lnv_node_is_valid(ui2, n1));
    LNV_CHECK_EQ_INT(lnv_node_set_float(ui2, n1, LNV_PROP_OPACITY, 0.25f), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_node_append(ui2, lnv_ui_root(ui2), n1), LNV_ERR_STALE_HANDLE);

    /* Worker thread: UI mutations fail WRONG_THREAD; lnv_ui_post succeeds & wakes host. */
    memset(&targ, 0, sizeof(targ));
    targ.ui = ui1;
    targ.root = lnv_ui_root(ui1);
    LNV_REQUIRE(lnv_thread_create(NULL, worker_thread_fn, &targ, "ui_worker", &th) == LNV_OK);
    lnv_thread_join(th);
    LNV_CHECK_EQ_INT(targ.set_res, LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(targ.post_res, LNV_OK);
    LNV_CHECK(g_request_frame_calls >= 1u);

    /* FIFO order for lnv_ui_post tasks in lnv_ui_update. */
    LNV_CHECK_OK(lnv_ui_post(ui1, posted_task_fn, &t_order1));
    LNV_CHECK_OK(lnv_ui_post(ui1, posted_task_fn, &t_order2));
    LNV_CHECK(lnv_ui_needs_frame(ui1, NULL));
    LNV_CHECK_OK(lnv_ui_update(ui1));
    LNV_CHECK_EQ_U64(t_order1, 2u);
    LNV_CHECK_EQ_U64(t_order2, 3u);

    lnv_ui_destroy(ui2);
    lnv_ui_destroy(ui1);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 2. Widget Class Registry, Inheritance, Init/Fini & Deferred Destroy ==================== */

static void test_registry_and_callbacks(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId cid = 0u, box_id = 0u, single_id = 0u, leaf_id = 0u;
    LnvPropId pid = 0u;
    LnvUiEventType ev_id = 0u;
    LnvPropertyInfo pinfo;
    LnvNode n = {0u};

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    /* Built-in Node, Control, Root auto-registered with generated IDs. */
    LNV_CHECK_OK(lnv_ui_find_widget(ui, "Node", &cid));
    LNV_CHECK_EQ_U64(cid, LNV_WIDGET_NODE);
    LNV_CHECK_OK(lnv_ui_find_widget(ui, "Control", &cid));
    LNV_CHECK_EQ_U64(cid, LNV_WIDGET_CONTROL);
    LNV_CHECK_OK(lnv_ui_find_widget(ui, "Root", &cid));
    LNV_CHECK_EQ_U64(cid, LNV_WIDGET_ROOT);

    /* Abstract classes and Root cannot be instantiated by users. */
    LNV_CHECK_EQ_INT(lnv_node_create(ui, LNV_WIDGET_NODE, &n), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_create(ui, LNV_WIDGET_CONTROL, &n), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_create(ui, LNV_WIDGET_ROOT, &n), LNV_ERR_INVALID_ARGUMENT);

    /* Built-in property IDs match generated LNV_PROP_* and maxWidth defaults to AUTO (INFINITY). */
    LNV_CHECK_OK(lnv_ui_find_property(ui, "opacity", &pid));
    LNV_CHECK_EQ_U64(pid, LNV_PROP_OPACITY);
    LNV_CHECK_OK(lnv_ui_property_info(ui, LNV_PROP_MAX_WIDTH, &pinfo));
    LNV_CHECK_EQ_U64(pinfo.type, LNV_VALUE_LENGTH);
    LNV_CHECK_EQ_U64(pinfo.default_value.u.length.unit, LNV_UNIT_AUTO);
    LNV_CHECK(lnv_ui_widget_has_property(ui, LNV_WIDGET_CONTROL, LNV_PROP_OPACITY));
    LNV_CHECK(lnv_ui_widget_has_property(ui, LNV_WIDGET_CONTROL, LNV_PROP_PADDING));
    LNV_CHECK(!lnv_ui_widget_has_property(ui, LNV_WIDGET_NODE, LNV_PROP_PADDING));

    /* Built-in events aligned with ui_widgets.h. */
    LNV_CHECK_OK(lnv_ui_find_event(ui, "onClick", &ev_id));
    LNV_CHECK_EQ_U64(ev_id, LNV_UI_EVENT_CLICK);
    LNV_CHECK_OK(lnv_ui_find_event(ui, "onScroll", &ev_id));
    LNV_CHECK_EQ_U64(ev_id, LNV_UI_EVENT_SCROLL);

    /* Custom registration & inheritance. */
    LNV_REQUIRE(register_test_classes(ui, &box_id, &single_id, &leaf_id) == LNV_OK);
    LNV_CHECK(box_id >= LNV_UI_CUSTOM_ID_FIRST);
    LNV_CHECK_OK(lnv_ui_find_event(ui, "onCustomPing", &ev_id));
    LNV_CHECK(ev_id >= LNV_UI_CUSTOM_ID_FIRST);
    LNV_CHECK_OK(lnv_ui_find_property(ui, "label", &pid));
    LNV_CHECK(lnv_ui_widget_has_property(ui, single_id, pid)); /* inherited from TestBox */

    /* Unknown base class, duplicate class name, and conflicting property type all rejected. */
    {
        LnvWidgetClassDesc bad;
        LnvPropertyDesc bad_prop;
        memset(&bad, 0, sizeof(bad));
        bad.size = (uint32_t)sizeof(bad);
        bad.name = "Orphan";
        bad.base = "NoSuchBase";
        bad.content = LNV_CONTENT_NONE;
        LNV_CHECK_EQ_INT(lnv_ui_register_widget(ui, &bad, NULL), LNV_ERR_NOT_FOUND);

        bad.name = "TestBox";
        bad.base = "Control";
        LNV_CHECK_EQ_INT(lnv_ui_register_widget(ui, &bad, NULL), LNV_ERR_ALREADY_EXISTS);

        memset(&bad_prop, 0, sizeof(bad_prop));
        bad_prop.name = "label";
        bad_prop.type = LNV_VALUE_INT32; /* conflicts with String */
        bad_prop.default_value.type = LNV_VALUE_INT32;
        bad.name = "Conflicter";
        bad.properties = &bad_prop;
        bad.property_count = 1u;
        LNV_CHECK_EQ_INT(lnv_ui_register_widget(ui, &bad, NULL), LNV_ERR_INVALID_ARGUMENT);
    }

    /* init failure prevents node creation; callbacks inherited by TestSingle; deferred destroy works. */
    g_init_calls = 0u;
    g_fini_calls = 0u;
    g_fail_next_init = true;
    LNV_CHECK_EQ_INT(lnv_node_create(ui, box_id, &n), LNV_ERR_IO);
    LNV_CHECK(n.id == 0u);
    LNV_CHECK_EQ_U64(g_init_calls, 1u);
    LNV_CHECK_EQ_U64(g_fini_calls, 0u);

    LNV_REQUIRE(lnv_node_create_by_name(ui, "TestSingle", &n) == LNV_OK);
    LNV_CHECK_EQ_U64(g_init_calls, 2u); /* inherited init from TestBox */
    /* Default focusable inherits class->focusable (TestBox = true, TestSingle = false). */
    LNV_CHECK(!lnv_node_get_bool(ui, n, LNV_PROP_FOCUSABLE));

    /* Test deferred destroy during property_changed callback. */
    {
        LnvNode bn = {0u};
        LNV_REQUIRE(lnv_node_create(ui, box_id, &bn) == LNV_OK);
        LNV_CHECK(lnv_node_get_bool(ui, bn, LNV_PROP_FOCUSABLE));
        /* Trigger property_changed cleanly without destroying. */
        LNV_CHECK_OK(lnv_node_set_float(ui, bn, LNV_PROP_OPACITY, 0.5f));
        lnv_node_destroy(ui, bn);
    }

    lnv_node_destroy(ui, n);
    LNV_CHECK_EQ_U64(g_fini_calls, 2u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 3. Node Tree Operations, Content Rules, Cycles, Depth Limit, Find ====================== */

static void test_node_tree(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId box_id = 0u, single_id = 0u, leaf_id = 0u;
    LnvNode root, a = {0u}, b = {0u}, c = {0u}, s = {0u}, leaf = {0u};
    int i;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(register_test_classes(ui, &box_id, &single_id, &leaf_id) == LNV_OK);
    root = lnv_ui_root(ui);

    LNV_REQUIRE(lnv_node_create(ui, box_id, &a) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, box_id, &b) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, box_id, &c) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, single_id, &s) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, leaf_id, &leaf) == LNV_OK);

    /* Root cannot be destroyed, detached, or moved. */
    lnv_node_destroy(ui, root);
    LNV_CHECK(lnv_node_is_valid(ui, root));
    LNV_CHECK_EQ_INT(lnv_node_detach(ui, root), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_append(ui, a, root), LNV_ERR_INVALID_ARGUMENT);

    /* Content rules: NONE rejects children; SINGLE allows 1 child; MULTIPLE allows many. */
    LNV_CHECK_EQ_INT(lnv_node_append(ui, leaf, a), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_node_append(ui, s, leaf));
    LNV_CHECK_EQ_INT(lnv_node_append(ui, s, a), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_node_detach(ui, leaf));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, s), 0u);

    /* Append, insert_before, sibling links, cycle rejection. */
    LNV_CHECK_OK(lnv_node_append(ui, root, a));
    LNV_CHECK_OK(lnv_node_append(ui, root, c));
    LNV_CHECK_OK(lnv_node_insert_before(ui, root, b, c));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 3u);
    LNV_CHECK(lnv_node_eq(lnv_node_first_child(ui, root), a));
    LNV_CHECK(lnv_node_eq(lnv_node_next_sibling(ui, a), b));
    LNV_CHECK(lnv_node_eq(lnv_node_next_sibling(ui, b), c));
    LNV_CHECK(lnv_node_eq(lnv_node_last_child(ui, root), c));
    LNV_CHECK(lnv_node_eq(lnv_node_prev_sibling(ui, c), b));

    LNV_CHECK_OK(lnv_node_append(ui, a, s));
    LNV_CHECK_EQ_INT(lnv_node_append(ui, s, a), LNV_ERR_INVALID_ARGUMENT); /* cycle */
    LNV_CHECK_EQ_INT(lnv_node_append(ui, a, a), LNV_ERR_INVALID_ARGUMENT); /* self cycle */

    /* Name lookup (document order) & user pointer. */
    LNV_CHECK_OK(lnv_node_set_name(ui, s, "target"));
    LNV_CHECK_OK(lnv_node_set_name(ui, c, "target"));
    LNV_CHECK(lnv_node_eq(lnv_ui_find(ui, root, "target"), s));
    LNV_CHECK(lnv_node_eq(lnv_ui_find(ui, c, "target"), c));
    LNV_CHECK_OK(lnv_node_set_name(ui, s, NULL));
    LNV_CHECK(lnv_node_eq(lnv_ui_find(ui, root, "target"), c));
    lnv_node_set_user(ui, b, (void *)(uintptr_t)0x1234u);
    LNV_CHECK(lnv_node_user(ui, b) == (void *)(uintptr_t)0x1234u);

    /* Subtree destroy invalidates parent and all descendants. */
    lnv_node_destroy(ui, a);
    LNV_CHECK(!lnv_node_is_valid(ui, a));
    LNV_CHECK(!lnv_node_is_valid(ui, s));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 2u);

    /* Max depth enforcement (LNV_UI_MAX_DEPTH = 256). */
    {
        LnvNode cur = root;
        LnvNode extra = {0u};
        for (i = 0; i < (int)LNV_UI_MAX_DEPTH; ++i) {
            LnvNode next = {0u};
            LNV_REQUIRE(lnv_node_create(ui, box_id, &next) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, cur, next) == LNV_OK);
            cur = next;
        }
        LNV_REQUIRE(lnv_node_create(ui, box_id, &extra) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_node_append(ui, cur, extra), LNV_ERR_LIMIT_EXCEEDED);
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 4. Property System: Types, Validation, Attached, Inherited, Shorthands ================= */

static void test_property_system(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId box_id = 0u, single_id = 0u, leaf_id = 0u;
    LnvPropId p_label = 0u, p_mode = 0u, p_flags = 0u, p_score = 0u, p_order = 0u;
    LnvNode root, box = {0u}, leaf = {0u};
    LnvValue v;
    size_t slen = 0u;
    const char *str;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(register_test_classes(ui, &box_id, &single_id, &leaf_id) == LNV_OK);
    root = lnv_ui_root(ui);

    LNV_REQUIRE(lnv_ui_find_property(ui, "label", &p_label) == LNV_OK);
    LNV_REQUIRE(lnv_ui_find_property(ui, "mode", &p_mode) == LNV_OK);
    LNV_REQUIRE(lnv_ui_find_property(ui, "tagFlags", &p_flags) == LNV_OK);
    LNV_REQUIRE(lnv_ui_find_property(ui, "score", &p_score) == LNV_OK);
    LNV_REQUIRE(lnv_ui_find_property(ui, "TestBox.order", &p_order) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, box_id, &box) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, leaf_id, &leaf) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, box) == LNV_OK);

    /* Applicability: own non-attached prop rejected on leaf; attached TestBox.order accepted before append (RFC-0011 §4.2). */
    LNV_CHECK_EQ_INT(lnv_node_set_string(ui, leaf, p_label, "nope"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_node_set_int(ui, leaf, p_order, 3));
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, leaf, p_order), 3);
    LNV_CHECK_EQ_INT(lnv_node_set_int(ui, leaf, p_order, 999), LNV_ERR_INVALID_ARGUMENT); /* range still validated */
    LNV_REQUIRE(lnv_node_append(ui, box, leaf) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, leaf, p_order), 3);

    /* Validation: type mismatch, min/max, NaN, Enum/Flags bounds, bad UTF-8 all rejected. */
    LNV_CHECK_EQ_INT(lnv_node_set_bool(ui, box, LNV_PROP_OPACITY, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_float(ui, box, LNV_PROP_OPACITY, -0.1f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_float(ui, box, LNV_PROP_OPACITY, 1.1f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_float(ui, box, LNV_PROP_OPACITY, NAN), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_int(ui, box, p_score, -1), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_int(ui, box, p_score, 101), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_enum(ui, box, p_mode, 3u), LNV_ERR_INVALID_ARGUMENT);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLAGS;
    v.u.bits = 0x8u; /* bit 3 out of 3-bit Flags */
    LNV_CHECK_EQ_INT(lnv_node_set(ui, box, p_flags, &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_string(ui, box, p_label, "\xFF\xFE"), LNV_ERR_INVALID_ARGUMENT);

    /* Valid sets & shorthands + deep copy of string/gradient brush. */
    LNV_CHECK_OK(lnv_node_set_string(ui, box, p_label, "Hello \xE4\xB8\x96\xE7\x95\x8C"));
    str = lnv_node_get_string(ui, box, p_label, &slen);
    LNV_CHECK(str != NULL && slen == 12u && strcmp(str, "Hello \xE4\xB8\x96\xE7\x95\x8C") == 0);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, box, p_label), LNV_SOURCE_LOCAL);

    {
        LnvGradientStop stops[2] = {
            {0.0f, {255, 0, 0, 255}},
            {1.0f, {0, 0, 255, 255}},
        };
        LnvValue bv;
        memset(&bv, 0, sizeof(bv));
        bv.type = LNV_VALUE_BRUSH;
        bv.u.brush.kind = LNV_PAINT_LINEAR_GRADIENT;
        bv.u.brush.p0 = lnv_vec2(0.0f, 0.0f);
        bv.u.brush.p1 = lnv_vec2(1.0f, 1.0f);
        bv.u.brush.stops = stops;
        bv.u.brush.stop_count = 2u;
        bv.u.brush.spread = LNV_GRADIENT_PAD;
        LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_BACKGROUND, &bv));
        stops[0].color.r = 0u; /* mutate caller stack array to verify deep copy */
        LNV_CHECK_OK(lnv_node_get(ui, box, LNV_PROP_BACKGROUND, &v));
        LNV_CHECK_EQ_U64(v.u.brush.stop_count, 2u);
        LNV_CHECK_EQ_U64(v.u.brush.stops[0].color.r, 255u);
    }

    /* Inherited property propagation on lnv_ui_update + local override + clear fallback. */
    LNV_CHECK_OK(lnv_node_set_float(ui, box, LNV_PROP_FONT_SIZE, 22.0f));
    LNV_CHECK_OK(lnv_node_set_color(ui, box, LNV_PROP_FOREGROUND, lnv_color8(10, 20, 30, 255)));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, leaf, LNV_PROP_FONT_SIZE), 22.0f, 1e-5f);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, leaf, LNV_PROP_FONT_SIZE), LNV_SOURCE_INHERITED);
    LNV_CHECK_OK(lnv_node_get(ui, leaf, LNV_PROP_FOREGROUND, &v));
    LNV_CHECK_EQ_U64(v.u.color.r, 10u);
    LNV_CHECK_EQ_U64(v.u.color.g, 20u);

    /* Local overrides inherited; clear reverts to inherited. */
    LNV_CHECK_OK(lnv_node_set_float(ui, leaf, LNV_PROP_FONT_SIZE, 11.0f));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, leaf, LNV_PROP_FONT_SIZE), 11.0f, 1e-5f);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, leaf, LNV_PROP_FONT_SIZE), LNV_SOURCE_LOCAL);
    LNV_CHECK_OK(lnv_node_clear(ui, leaf, LNV_PROP_FONT_SIZE));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, leaf, LNV_PROP_FONT_SIZE), 22.0f, 1e-5f);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, leaf, LNV_PROP_FONT_SIZE), LNV_SOURCE_INHERITED);

    /* Clear parent reverts child back to Root's Default Light theme fontSize (14.0f INHERITED),
       and with an empty theme reverts all the way back to DEFAULT. */
    LNV_CHECK_OK(lnv_node_clear(ui, box, LNV_PROP_FONT_SIZE));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, leaf, LNV_PROP_FONT_SIZE), LNV_SOURCE_INHERITED);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, leaf, LNV_PROP_FONT_SIZE), 14.0f, 1e-5f);
    {
        LnvThemeDesc empty_td = lnv_theme_desc_default();
        LnvTheme *empty_theme = NULL;
        LNV_REQUIRE(lnv_theme_create(ctx, &empty_td, &empty_theme) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_set_theme(ui, empty_theme));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_EQ_U64(lnv_node_value_source(ui, leaf, LNV_PROP_FONT_SIZE), LNV_SOURCE_DEFAULT);
        LNV_CHECK_NEAR(lnv_node_get_float(ui, leaf, LNV_PROP_FONT_SIZE), 14.0f, 1e-5f);
        lnv_theme_release(empty_theme);
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 5. Animation Layer & Zero Steady-State Heap Allocations ================================ */

static uint32_t g_anim_completed = 0u;

static void on_anim_complete_cb(const LnvAnimCallbackInfo *info, void *user)
{
    LNV_UNUSED(info);
    LNV_UNUSED(user);
    g_anim_completed++;
}

static void test_animation_layer_and_zero_alloc(void)
{
    CountAllocState cas;
    LnvAllocator ca;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId box_id = 0u, single_id = 0u, leaf_id = 0u;
    LnvNode box = {0u};
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvValue target;
    LnvAnim anim = {0u};
    int64_t deadline = 0;

    memset(&cas, 0, sizeof(cas));
    ca.alloc = ca_alloc;
    ca.realloc = ca_realloc;
    ca.free = ca_free;
    ca.user = &cas;
    cd.allocator = &ca;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(register_test_classes(ui, &box_id, &single_id, &leaf_id) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, box_id, &box) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), box) == LNV_OK);

    /* Non-animatable property rejected. */
    memset(&target, 0, sizeof(target));
    target.type = LNV_VALUE_BOOL;
    target.u.b = false;
    LNV_CHECK_EQ_INT(lnv_node_animate_to(ui, box, LNV_PROP_ENABLED, &target, 100 * LNV_NS_PER_MS,
                                         lnv_easing_preset(LNV_EASE_LINEAR), NULL),
                     LNV_ERR_INVALID_ARGUMENT);

    /* Mismatched length units (DP vs PX) or AUTO rejected. */
    LNV_CHECK_OK(lnv_node_set_length(ui, box, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    memset(&target, 0, sizeof(target));
    target.type = LNV_VALUE_LENGTH;
    target.u.length = lnv_length(200.0f, LNV_UNIT_PX);
    LNV_CHECK_EQ_INT(lnv_node_animate_to(ui, box, LNV_PROP_WIDTH, &target, 100 * LNV_NS_PER_MS,
                                         lnv_easing_preset(LNV_EASE_LINEAR), NULL),
                     LNV_ERR_INVALID_ARGUMENT);

    /* Animate opacity from local 0.2 -> 0.8 with FILL_NONE: falls back to local 0.2 on completion. */
    LNV_CHECK_OK(lnv_node_set_float(ui, box, LNV_PROP_OPACITY, 0.2f));
    fi.width = 800.0f;
    fi.height = 600.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = 1000 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    memset(&target, 0, sizeof(target));
    target.type = LNV_VALUE_FLOAT;
    target.u.f = 0.8f;
    LNV_CHECK_OK(lnv_node_animate_to(ui, box, LNV_PROP_OPACITY, &target, 200 * LNV_NS_PER_MS,
                                     lnv_easing_preset(LNV_EASE_LINEAR), &anim));
    LNV_CHECK(lnv_ui_needs_frame(ui, &deadline));

    /* Steady-state frames during active animation MUST allocate 0 heap bytes (RFC-0011 §14). */
    {
        uint64_t allocs_before = cas.allocs;
        uint64_t reallocs_before = cas.reallocs;

        /* First tick anchors start at t=1000ms. */
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_EQ_U64(lnv_node_value_source(ui, box, LNV_PROP_OPACITY), LNV_SOURCE_ANIMATION);
        LNV_CHECK_NEAR(lnv_node_get_float(ui, box, LNV_PROP_OPACITY), 0.2f, 1e-4f);

        /* Halfway t=1100ms -> opacity 0.5. */
        fi.time_ns = 1100 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_EQ_U64(lnv_node_value_source(ui, box, LNV_PROP_OPACITY), LNV_SOURCE_ANIMATION);
        LNV_CHECK_NEAR(lnv_node_get_float(ui, box, LNV_PROP_OPACITY), 0.5f, 1e-4f);

        /* Local scalar set during steady state also performs 0 allocs. */
        LNV_CHECK_OK(lnv_node_set_float(ui, box, LNV_PROP_OPACITY, 0.3f));
        /* Animation layer still overrides local while active. */
        LNV_CHECK_EQ_U64(lnv_node_value_source(ui, box, LNV_PROP_OPACITY), LNV_SOURCE_ANIMATION);

        /* End t=1200ms -> FILL_NONE removes animation layer, falls back to local 0.3! */
        fi.time_ns = 1200 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_EQ_U64(lnv_node_value_source(ui, box, LNV_PROP_OPACITY), LNV_SOURCE_LOCAL);
        LNV_CHECK_NEAR(lnv_node_get_float(ui, box, LNV_PROP_OPACITY), 0.3f, 1e-4f);

        LNV_CHECK_EQ_U64(cas.allocs, allocs_before);
        LNV_CHECK_EQ_U64(cas.reallocs, reallocs_before);
    }
    lnv_anim_destroy(lnv_ui_anim_driver(ui), anim);

    /* Idle UI reports needs_frame == false and deadline == INT64_MAX. */
    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
    LNV_CHECK_EQ_INT(deadline, INT64_MAX);

    /* Writing an equal gradient brush performs ZERO temporary heap allocations (#83 follow-up). */
    {
        LnvGradientStop stops[2];
        LnvValue bv;
        uint64_t a0, r0;
        stops[0].offset = 0.0f;
        stops[0].color = lnv_color8(255u, 0u, 0u, 255u);
        stops[1].offset = 1.0f;
        stops[1].color = lnv_color8(0u, 0u, 255u, 255u);
        memset(&bv, 0, sizeof(bv));
        bv.type = LNV_VALUE_BRUSH;
        bv.u.brush.kind = LNV_PAINT_LINEAR_GRADIENT;
        bv.u.brush.stops = stops;
        bv.u.brush.stop_count = 2u;
        bv.u.brush.spread = LNV_GRADIENT_PAD;
        LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_BACKGROUND, &bv));
        a0 = cas.allocs;
        r0 = cas.reallocs;
        LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_BACKGROUND, &bv));
        LNV_CHECK_EQ_U64(cas.allocs - a0, 0u);
        LNV_CHECK_EQ_U64(cas.reallocs - r0, 0u);
        LNV_CHECK_OK(lnv_ui_update(ui));
    }

    /* FILL_FORWARDS + delayed start deadline + user on_complete + reduced motion. */
    {
        LnvAnimDesc ad;
        LnvAnim a2 = {0u};
        g_anim_completed = 0u;
        memset(&ad, 0, sizeof(ad));
        ad.size = (uint32_t)sizeof(ad);
        ad.from = lnv_anim_value_f32(0.3f);
        ad.to = lnv_anim_value_f32(0.9f);
        ad.delay_ns = 100 * LNV_NS_PER_MS;
        ad.duration_ns = 200 * LNV_NS_PER_MS;
        ad.easing = lnv_easing_preset(LNV_EASE_LINEAR);
        ad.fill_mode = LNV_ANIM_FILL_FORWARDS;
        ad.on_complete = on_anim_complete_cb;
        LNV_CHECK_OK(lnv_node_animate(ui, box, LNV_PROP_OPACITY, &ad, &a2));

        /* Step once at t=1200ms so animation enters DELAYED with deadline at 1300ms. */
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
        LNV_CHECK_EQ_INT(deadline, 1300 * LNV_NS_PER_MS);

        /* Enable reduced motion: completes immediately on next step and holds 0.9 (FORWARDS). */
        lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(ui), true);
        fi.time_ns = 1210 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_EQ_U64(g_anim_completed, 1u);
        LNV_CHECK_EQ_U64(lnv_node_value_source(ui, box, LNV_PROP_OPACITY), LNV_SOURCE_ANIMATION);
        LNV_CHECK_NEAR(lnv_node_get_float(ui, box, LNV_PROP_OPACITY), 0.9f, 1e-4f);
        lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(ui), false);
    }

    /* Destroying a node cancels its active animations cleanly. */
    LNV_CHECK_OK(lnv_node_animate_to(ui, box, LNV_PROP_OPACITY, &target, 500 * LNV_NS_PER_MS,
                                     lnv_easing_preset(LNV_EASE_LINEAR), NULL));
    lnv_node_destroy(ui, box);
    fi.time_ns = 1500 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(cas.live_bytes, 0u);
}

/* ==== 6. Randomized Tree Property Test (1000 ops, invariants + zero leaks) =================== */

static uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void verify_tree_invariants(const LnvUi *ui, LnvNode node, uint32_t depth)
{
    uint32_t count = 0u;
    LnvNode c = lnv_node_first_child(ui, node);
    LnvNode prev = {0u};
    LNV_CHECK(depth <= LNV_UI_MAX_DEPTH);
    while (c.id != 0u) {
        LNV_CHECK(lnv_node_is_valid(ui, c));
        LNV_CHECK(lnv_node_eq(lnv_node_parent(ui, c), node));
        LNV_CHECK(lnv_node_eq(lnv_node_prev_sibling(ui, c), prev));
        verify_tree_invariants(ui, c, depth + 1u);
        prev = c;
        c = lnv_node_next_sibling(ui, c);
        count++;
    }
    LNV_CHECK(lnv_node_eq(lnv_node_last_child(ui, node), prev));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, node), count);
}

static void test_randomized_tree_ops(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId box_id = 0u, single_id = 0u, leaf_id = 0u;
    LnvNode pool[128];
    uint32_t pool_n = 0u;
    uint32_t rng = 0x20261208u;
    uint32_t step;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(register_test_classes(ui, &box_id, &single_id, &leaf_id) == LNV_OK);
    pool[pool_n++] = lnv_ui_root(ui);

    for (step = 0u; step < 1000u; ++step) {
        uint32_t op = xorshift32(&rng) % 6u;
        if (op == 0u && pool_n < 128u) {
            LnvNode n = {0u};
            if (lnv_node_create(ui, box_id, &n) == LNV_OK) pool[pool_n++] = n;
        } else if (op == 1u && pool_n > 1u) {
            uint32_t pi = xorshift32(&rng) % pool_n;
            uint32_t ci = 1u + (xorshift32(&rng) % (pool_n - 1u));
            (void)lnv_node_append(ui, pool[pi], pool[ci]);
        } else if (op == 2u && pool_n > 2u) {
            uint32_t pi = xorshift32(&rng) % pool_n;
            uint32_t ci = 1u + (xorshift32(&rng) % (pool_n - 1u));
            LnvNode first = lnv_node_first_child(ui, pool[pi]);
            (void)lnv_node_insert_before(ui, pool[pi], pool[ci], first);
        } else if (op == 3u && pool_n > 1u) {
            uint32_t ci = 1u + (xorshift32(&rng) % (pool_n - 1u));
            (void)lnv_node_detach(ui, pool[ci]);
        } else if (op == 4u && pool_n > 4u) {
            uint32_t ci = 1u + (xorshift32(&rng) % (pool_n - 1u));
            lnv_node_destroy(ui, pool[ci]);
            /* Compact invalid handles from pool. */
            {
                uint32_t w = 1u, r_idx;
                for (r_idx = 1u; r_idx < pool_n; ++r_idx) {
                    if (lnv_node_is_valid(ui, pool[r_idx])) pool[w++] = pool[r_idx];
                }
                pool_n = w;
            }
        } else if (op == 5u && pool_n > 1u) {
            uint32_t ci = xorshift32(&rng) % pool_n;
            (void)lnv_node_set_float(ui, pool[ci], LNV_PROP_OPACITY, (float)(xorshift32(&rng) % 101u) / 100.0f);
        }
        if ((step & 63u) == 0u) {
            verify_tree_invariants(ui, lnv_ui_root(ui), 0u);
        }
    }
    verify_tree_invariants(ui, lnv_ui_root(ui), 0u);
    LNV_CHECK_OK(lnv_ui_update(ui));

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 7. Compact Storage & 10,000-Node Memory Budget (<= 512 B/node, RFC-0011 §4.3) ========== */

static void test_compact_storage_10k_nodes(void)
{
    CountAllocState cas;
    LnvAllocator ca;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId row_id = 0u, col_id = 0u, text_id = 0u, btn_id = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root;
    uint64_t bytes_before, bytes_after, per_node;
    uint32_t i, j, created = 0u;

    memset(&cas, 0, sizeof(cas));
    memset(&ca, 0, sizeof(ca));
    ca.alloc = ca_alloc;
    ca.realloc = ca_realloc;
    ca.free = ca_free;
    ca.user = &cas;

    cd.allocator = &ca;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.base = "Control";
    wd.content = LNV_CONTENT_MULTIPLE;
    wd.name = "Row";
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &row_id) == LNV_OK);
    wd.name = "Column";
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &col_id) == LNV_OK);
    wd.content = LNV_CONTENT_NONE;
    wd.name = "Text";
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &text_id) == LNV_OK);
    wd.content = LNV_CONTENT_SINGLE;
    wd.focusable = true;
    wd.name = "Button";
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &btn_id) == LNV_OK);

    /* Set inheritable properties on Root: must NOT copy property slots into descendants. */
    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_set_float(ui, root, LNV_PROP_FONT_SIZE, 16.0f));
    LNV_CHECK_OK(lnv_node_set_color(ui, root, LNV_PROP_FOREGROUND, lnv_color8(20u, 30u, 40u, 255u)));
    LNV_CHECK_OK(lnv_node_set_string(ui, root, LNV_PROP_FONT_FAMILY, "Inter"));
    LNV_CHECK_OK(lnv_node_set_string(ui, root, LNV_PROP_LANG, "en-US"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, root, LNV_PROP_DIRECTION, 2u)); /* rtl */

    bytes_before = cas.live_bytes;
    /* Build 10,000 mixed nodes: 200 Columns * (1 Row + 48 leaf Text/Button) = 10,000 nodes. */
    for (i = 0u; i < 200u; ++i) {
        LnvNode col = {0u}, row = {0u};
        LNV_REQUIRE(lnv_node_create(ui, col_id, &col) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, root, col) == LNV_OK);
        created++;
        LNV_REQUIRE(lnv_node_create(ui, row_id, &row) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, row) == LNV_OK);
        created++;
        for (j = 0u; j < 48u; ++j) {
            LnvNode leaf = {0u};
            LnvWidgetClassId cid = (j & 1u) == 0u ? text_id : btn_id;
            LNV_REQUIRE(lnv_node_create(ui, cid, &leaf) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, row, leaf) == LNV_OK);
            created++;
        }
    }
    LNV_CHECK_EQ_U64(created, 10000u);
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* Verify inherited properties resolve accurately on deep leaf without slot copies. */
    {
        LnvNode sample_col = lnv_node_first_child(ui, root);
        LnvNode sample_row = lnv_node_first_child(ui, sample_col);
        LnvNode sample_leaf = lnv_node_first_child(ui, sample_row);
        LnvValue v;
        LNV_CHECK_NEAR(lnv_node_get_float(ui, sample_leaf, LNV_PROP_FONT_SIZE), 16.0f, 1e-5f);
        LNV_CHECK_EQ_U64(lnv_node_value_source(ui, sample_leaf, LNV_PROP_FONT_SIZE), LNV_SOURCE_INHERITED);
        LNV_CHECK_OK(lnv_node_get(ui, sample_leaf, LNV_PROP_FOREGROUND, &v));
        LNV_CHECK_EQ_U64(v.u.color.r, 20u);
        LNV_CHECK_EQ_U64(lnv_node_value_source(ui, sample_leaf, LNV_PROP_FOREGROUND), LNV_SOURCE_INHERITED);
        LNV_CHECK_OK(lnv_node_get(ui, sample_leaf, LNV_PROP_DIRECTION, &v));
        LNV_CHECK_EQ_U64(v.u.bits, 2u);
    }

    bytes_after = cas.live_bytes;
    per_node = (bytes_after - bytes_before) / (uint64_t)created;
    LNV_CHECK(per_node <= 512u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(ui_core) = {
    {"ui.core.lifecycle_and_threads", test_lifecycle_and_threads},
    {"ui.core.registry_and_callbacks", test_registry_and_callbacks},
    {"ui.core.node_tree", test_node_tree},
    {"ui.core.property_system", test_property_system},
    {"ui.core.animation_and_zero_alloc", test_animation_layer_and_zero_alloc},
    {"ui.core.randomized_tree_ops", test_randomized_tree_ops},
    {"ui.core.compact_storage_10k_nodes", test_compact_storage_10k_nodes},
};
LNV_TEST_SUITE_COUNT(ui_core);
