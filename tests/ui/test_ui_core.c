/*
 * Lunivect UI core unit tests (T2-UI-01 PR 1: node tree, property system, animation layer,
 * widget registry, zero steady-state allocations, and randomized tree property testing).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "ui_internal.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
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
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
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
    d.name = "TestSingle"; /* no code of its own: it has the callbacks of TestBox, and their state */
    d.base = "TestBox";
    d.content = LNV_CONTENT_SINGLE;
    d.semantic_role = LNV_ROLE_GROUP;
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

/* [10#6] Fail every allocation of lnv_ui_register_widget in turn. A failed registration must free what it
   allocated exactly once with the size it allocated (the tracking allocator panics otherwise) and leave no
   property or event behind, so that registering the class again works and owns its properties. */
static const char *const g_oom_reg_modes[] = {"off", "on", "auto"};

static void oom_reg_desc(LnvWidgetClassDesc *d, LnvPropertyDesc props[3], LnvEventDesc *ev)
{
    memset(props, 0, 3u * sizeof(LnvPropertyDesc));
    props[0].name = "OomBox.mode"; /* new; ENUM with value names; inherited */
    props[0].type = LNV_VALUE_ENUM;
    props[0].flags = LNV_PROP_AFFECTS_RENDER | LNV_PROP_INHERITS;
    props[0].default_value.type = LNV_VALUE_ENUM;
    props[0].default_value.u.bits = 1u;
    props[0].value_names = g_oom_reg_modes;
    props[0].value_name_count = 3u;
    props[0].min_value = -INFINITY;
    props[0].max_value = INFINITY;
    props[1].name = "opacity"; /* built-in: a class default */
    props[1].type = LNV_VALUE_FLOAT;
    props[1].flags = LNV_PROP_AFFECTS_RENDER;
    props[1].default_value.type = LNV_VALUE_FLOAT;
    props[1].default_value.u.f = 0.5f;
    props[1].min_value = 0.0f;
    props[1].max_value = 1.0f;
    props[2].name = "OomBox.label"; /* new; string default */
    props[2].type = LNV_VALUE_STRING;
    props[2].flags = LNV_PROP_AFFECTS_MEASURE | LNV_PROP_INHERITS;
    props[2].default_value.type = LNV_VALUE_STRING;
    props[2].default_value.u.str.ptr = "oom";
    props[2].default_value.u.str.len = 3u;
    props[2].min_value = -INFINITY;
    props[2].max_value = INFINITY;
    ev->name = "onOomPing";
    ev->routing = LNV_ROUTING_BUBBLE;
    memset(d, 0, sizeof(*d));
    d->size = (uint32_t)sizeof(*d);
    d->name = "OomBox";
    d->base = "Control";
    d->content = LNV_CONTENT_MULTIPLE;
    d->properties = props;
    d->property_count = 3u;
    d->events = ev;
    d->event_count = 1u;
}

static void test_register_widget_oom_sweep(void)
{
    LnvPropertyDesc props[3];
    LnvEventDesc ev;
    LnvWidgetClassDesc d;
    int64_t step;
    bool registered = false;

    oom_reg_desc(&d, props, &ev);
    for (step = 0; step < 256 && !registered; ++step) {
        LnvTrackingAllocator tracker;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvWidgetClassId cls = 0u;
        LnvResult r;

        lnv_tracking_allocator_init(&tracker, NULL);
        cd.allocator = &tracker.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        lnv_tracking_allocator_fail_after(&tracker, step);
        r = lnv_ui_register_widget(ui, &d, &cls);
        lnv_tracking_allocator_fail_after(&tracker, -1);
        if (r == LNV_OK) {
            registered = true;
        } else {
            LnvPropId pid = 0u;
            LnvUiEventType et = 0u;
            LnvPropertyInfo info;
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK_EQ_INT(lnv_ui_find_widget(ui, "OomBox", &cls), LNV_ERR_NOT_FOUND);
            LNV_CHECK_EQ_INT(lnv_ui_find_property(ui, "OomBox.mode", &pid), LNV_ERR_NOT_FOUND);
            LNV_CHECK_EQ_INT(lnv_ui_find_property(ui, "OomBox.label", &pid), LNV_ERR_NOT_FOUND);
            LNV_CHECK_EQ_INT(lnv_ui_find_event(ui, "onOomPing", &et), LNV_ERR_NOT_FOUND);
            LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &cls));
            LNV_CHECK_OK(lnv_ui_find_property(ui, "OomBox.mode", &pid));
            LNV_CHECK_OK(lnv_ui_property_info(ui, pid, &info));
            LNV_CHECK_EQ_U64(info.owner, cls);
        }
        {
            LnvNode node = {0u};
            LNV_CHECK_OK(lnv_node_create(ui, cls, &node));
            LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), node));
            LNV_CHECK_OK(lnv_ui_update(ui));
        }
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        {
            LnvAllocStats stats;
            lnv_tracking_allocator_stats(&tracker, &stats);
            LNV_CHECK_EQ_U64(stats.live_count, 0u);
        }
        lnv_tracking_allocator_destroy(&tracker);
    }
    LNV_CHECK(registered);
}

/* Gemini review [28#28]: a widget init that fails must leave nothing behind. Init attaches the new node to the root,
   gives it a child, a name and a handler, then fails; fini must not run for a node that was never created. */
typedef struct InitProbe {
    int mode; /* 0: succeed, 1: fail, 2: destroy self then fail */
    LnvNode child;
    uint32_t fini_calls;
} InitProbe;
static InitProbe g_init_probe;

static void init_probe_handler(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(event);
    LNV_UNUSED(user);
}

static LnvResult init_probe_init(const LnvWidgetSelf *self)
{
    LnvWidgetClassId col = 0u;
    LnvNode child = {0u};
    LnvResult r = lnv_ui_find_widget(self->ui, "Column", &col);
    if (r == LNV_OK) r = lnv_node_create(self->ui, col, &child);
    if (r == LNV_OK) r = lnv_node_append(self->ui, self->node, child);
    if (r == LNV_OK) r = lnv_node_append(self->ui, lnv_ui_root(self->ui), self->node);
    if (r == LNV_OK) r = lnv_node_set_name(self->ui, self->node, "init-probe");
    if (r == LNV_OK) r = lnv_node_on(self->ui, self->node, LNV_UI_EVENT_POINTER_DOWN, 0u, init_probe_handler, NULL, NULL);
    g_init_probe.child = child;
    if (r != LNV_OK) return r;
    if (g_init_probe.mode == 2) lnv_node_destroy(self->ui, self->node);
    return g_init_probe.mode == 0 ? LNV_OK : LNV_ERR_INVALID_DATA;
}

static void init_probe_fini(const LnvWidgetSelf *self)
{
    LNV_UNUSED(self);
    g_init_probe.fini_calls++;
}

static LnvWidgetCallbacks g_init_probe_cb = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    init_probe_init, init_probe_fini, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

static void test_widget_init_failure_undoes_init(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassDesc d;
    LnvWidgetClassId cls = 0u;
    LnvNode node = {0u};
    LnvAllocStats first, after;
    int mode;

    memset(&first, 0, sizeof(first));
    memset(&after, 0, sizeof(after));
    lnv_tracking_allocator_init(&tracker, NULL);
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "InitProbe";
    d.base = "Control";
    d.content = LNV_CONTENT_MULTIPLE;
    d.callbacks = &g_init_probe_cb;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &d, &cls) == LNV_OK);

    memset(&g_init_probe, 0, sizeof(g_init_probe));
    LNV_REQUIRE(lnv_node_create(ui, cls, &node) == LNV_OK);
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, lnv_ui_root(ui)), 1u);
    lnv_node_destroy(ui, node);
    LNV_CHECK_EQ_U64(g_init_probe.fini_calls, 1u);

    /* Each failing mode runs twice: the first run may grow containers for good, the second must not allocate. */
    for (mode = 1; mode <= 2; ++mode) {
        int run;
        for (run = 0; run < 2; ++run) {
            memset(&g_init_probe, 0, sizeof(g_init_probe));
            g_init_probe.mode = mode;
            node.id = 0u;
            LNV_CHECK_EQ_INT(lnv_node_create(ui, cls, &node), LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_U64(node.id, 0u);
            LNV_CHECK_EQ_U64(g_init_probe.fini_calls, 0u);
            /* Not left in the root's child list, and the child it created is gone too. */
            LNV_CHECK_EQ_U64(lnv_node_child_count(ui, lnv_ui_root(ui)), 0u);
            LNV_CHECK_EQ_U64(lnv_node_first_child(ui, lnv_ui_root(ui)).id, 0u);
            LNV_CHECK(g_init_probe.child.id != 0u);
            LNV_CHECK_EQ_INT(lnv_node_set_name(ui, g_init_probe.child, "orphan"), LNV_ERR_STALE_HANDLE);
            LNV_CHECK_OK(lnv_ui_update(ui));
            lnv_tracking_allocator_stats(&tracker, run == 0 ? &first : &after);
        }
        LNV_CHECK_EQ_U64(after.live_count, first.live_count);
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &after);
    LNV_CHECK_EQ_U64(after.live_count, 0u);
    lnv_tracking_allocator_destroy(&tracker);
}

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
    ca = lnv_allocator_init();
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
    ca = lnv_allocator_init();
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

/* KI-2409: a clock, a counter or a log shows a new text again and again. The table of the strings cleans itself then, and does not double each time. */
static void test_new_strings_keep_memory(void)
{
    enum { KEPT = 300, WARM = 2000, TURNS = 40000 };
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvAllocator ca = lnv_allocator_init();
    CountAllocState cas;
    LnvWidgetClassDesc wd;
    LnvWidgetClassId text_id = 0u;
    static LnvNode kept[KEPT];
    LnvNode clock = {0u};
    uint64_t warm = 0u;
    char text[32];
    uint32_t i;

    memset(&cas, 0, sizeof(cas));
    ca.alloc = ca_alloc;
    ca.realloc = ca_realloc;
    ca.free = ca_free;
    ca.user = &cas;
    cd.allocator = &ca;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.base = "Control";
    wd.name = "Text";
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &text_id) == LNV_OK);
    for (i = 0u; i < KEPT; ++i) {
        LNV_REQUIRE(lnv_node_create(ui, text_id, &kept[i]) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), kept[i]) == LNV_OK);
        (void)snprintf(text, sizeof(text), "kept %u", (unsigned)i);
        LNV_CHECK_OK(lnv_node_set_string(ui, kept[i], LNV_PROP_LANG, text));
    }
    LNV_REQUIRE(lnv_node_create(ui, text_id, &clock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), clock) == LNV_OK);

    for (i = 0u; i < WARM + TURNS; ++i) {
        (void)snprintf(text, sizeof(text), "turn %07u", (unsigned)i);
        LNV_CHECK_OK(lnv_node_set_string(ui, clock, LNV_PROP_LANG, text));
        if (i % 100u == 99u) LNV_CHECK_OK(lnv_ui_update(ui));
        if (i == WARM - 1u) warm = cas.live_bytes;
    }
    printf("  %llu bytes after %u texts, %llu after %u\n", (unsigned long long)warm, (unsigned)WARM, (unsigned long long)cas.live_bytes,
           (unsigned)(WARM + TURNS));
    LNV_CHECK_EQ_U64(cas.live_bytes, warm);

    /* What stays is still found: the same text again is no new string. */
    for (i = 0u; i < KEPT; ++i) {
        LnvValue v;
        memset(&v, 0, sizeof(v));
        (void)snprintf(text, sizeof(text), "kept %u", (unsigned)i);
        LNV_CHECK_OK(lnv_node_get(ui, kept[i], LNV_PROP_LANG, &v));
        LNV_CHECK(v.u.str.len == strlen(text) && memcmp(v.u.str.ptr, text, v.u.str.len) == 0);
        LNV_CHECK_OK(lnv_node_set_string(ui, clock, LNV_PROP_LANG, text));
        LNV_CHECK(cas.live_bytes < warm);
    }
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(cas.live_bytes, 0u);
}

/* ==== 8. Re-entrancy Regressions (T5-QA-01) ================================================= */

/* A widget whose callbacks destroy nodes, create nodes, or start animations while the UI is still
   working on the node that triggered them. `state_size > 0` puts the widget state on the heap, so a
   write through a stale state pointer is visible to AddressSanitizer. */
typedef struct ReState {
    uint32_t magic;
} ReState;

static LnvNode g_re_destroy_on_prop; /* destroyed from its own property_changed */
static void (*g_re_prop_hook)(const LnvWidgetSelf *self, LnvPropId prop);
static uint32_t g_re_fini_calls;

static LnvResult re_init(const LnvWidgetSelf *self)
{
    ((ReState *)self->state)->magic = 0x5EE7u;
    return LNV_OK;
}

static void re_fini(const LnvWidgetSelf *self)
{
    ReState *st = (ReState *)self->state;
    LNV_CHECK_EQ_U64(st->magic, 0x5EE7u);
    st->magic = 0u;
    g_re_fini_calls++;
}

static void re_prop_changed(const LnvWidgetSelf *self, LnvPropId prop)
{
    if (g_re_destroy_on_prop.id != 0u && self->node.id == g_re_destroy_on_prop.id) {
        g_re_destroy_on_prop.id = 0u;
        lnv_node_destroy(self->ui, self->node);
        LNV_CHECK(!lnv_node_is_valid(self->ui, self->node));
    }
    if (g_re_prop_hook != NULL) g_re_prop_hook(self, prop);
}

static LnvResult re_register(LnvUi *ui, LnvWidgetClassId *out_cls)
{
    LnvWidgetCallbacks cb;
    LnvWidgetClassDesc d;
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.init = re_init;
    cb.fini = re_fini;
    cb.property_changed = re_prop_changed;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "ReBox";
    d.base = "Control";
    d.content = LNV_CONTENT_MULTIPLE;
    d.semantic_role = LNV_ROLE_GROUP;
    d.focusable = true;
    d.callbacks = &cb;
    d.state_size = sizeof(ReState);
    d.state_align = LNV_ALIGNOF(ReState);
    return lnv_ui_register_widget(ui, &d, out_cls);
}

static void re_reset_globals(void)
{
    memset(&g_re_destroy_on_prop, 0, sizeof(g_re_destroy_on_prop));
    g_re_prop_hook = NULL;
    g_re_fini_calls = 0u;
}

static void re_step(LnvUi *ui, int64_t time_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

/* [10#4] A style change notifies property_changed; the widget destroys itself there. The style pass
   must stop touching the node and still style the node's later siblings. */
static void test_reentry_style_prop_changed_destroy(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvTheme *th = NULL;
    LnvWidgetClassId re_id = 0u;
    LnvNode victim = {0u}, sibling = {0u};
    LnvUiDesc ud = lnv_ui_desc_default();

    re_reset_globals();
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    {
        LnvStyleSetter setters[2];
        LnvStyleRule rule;
        LnvThemeDesc td = lnv_theme_desc_default();
        memset(setters, 0, sizeof(setters));
        setters[0].property = "opacity";
        setters[0].value.type = LNV_VALUE_FLOAT;
        setters[0].value.u.f = 0.5f;
        setters[0].transition_easing = lnv_easing_preset(LNV_EASE_LINEAR);
        setters[1].property = "background";
        setters[1].value.type = LNV_VALUE_COLOR;
        setters[1].value.u.color = lnv_color8(10u, 20u, 30u, 255u);
        setters[1].transition_easing = lnv_easing_preset(LNV_EASE_LINEAR);
        memset(&rule, 0, sizeof(rule));
        rule.widget = "ReBox";
        rule.setters = setters;
        rule.setter_count = 2u;
        td.rules = &rule;
        td.rule_count = 1u;
        LNV_REQUIRE(lnv_theme_create(ctx, &td, &th) == LNV_OK);
    }
    ud.theme = th;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(re_register(ui, &re_id) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, re_id, &victim) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, re_id, &sibling) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), victim) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), sibling) == LNV_OK);

    g_re_destroy_on_prop = victim;
    re_step(ui, 10 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_node_is_valid(ui, victim));
    LNV_CHECK_EQ_U64(g_re_fini_calls, 1u);
    LNV_CHECK(lnv_node_is_valid(ui, sibling));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, lnv_ui_root(ui)), 1u);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, sibling, LNV_PROP_OPACITY), 0.5f, 1e-5f);

    lnv_ui_destroy(ui);
    lnv_theme_release(th);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct ReSemLog {
    uint32_t count;
    uint32_t foreign; /* events naming a node handle this test never created */
    LnvNode known[2];
} ReSemLog;

static void re_sem_observer(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    ReSemLog *log = (ReSemLog *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        uint64_t id = events[i].id.node.id;
        log->count++;
        if (id != 0u && id != log->known[0].id && id != log->known[1].id) log->foreign++;
    }
}

/* [10#4] lnv_node_set: property_changed destroys the node; the setter must not go on to report the
   change of a node that no longer exists (it used to read the released record). */
static void test_reentry_set_prop_changed_destroy(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassId re_id = 0u;
    LnvNode victim = {0u};
    ReSemLog log;

    re_reset_globals();
    memset(&log, 0, sizeof(log));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(re_register(ui, &re_id) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, re_id, &victim) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), victim) == LNV_OK);
    log.known[0] = lnv_ui_root(ui);
    log.known[1] = victim;
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, re_sem_observer, &log));
    re_step(ui, 10 * LNV_NS_PER_MS);

    g_re_destroy_on_prop = victim;
    LNV_CHECK_OK(lnv_node_set_string(ui, victim, LNV_PROP_ACCESSIBLE_NAME, "gone"));
    LNV_CHECK(!lnv_node_is_valid(ui, victim));
    LNV_CHECK_EQ_U64(g_re_fini_calls, 1u);
    re_step(ui, 20 * LNV_NS_PER_MS);
    LNV_CHECK(log.count > 0u);
    LNV_CHECK_EQ_U64(log.foreign, 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static LnvNode g_re_destroy_on_focus_lost; /* destroyed from a FOCUS_LOST handler */
static LnvNode g_re_spawned;              /* created from a FOCUS_GAINED handler */

static void re_on_focus_lost(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ev);
    LNV_UNUSED(user);
    if (g_re_destroy_on_focus_lost.id != 0u) {
        LnvNode victim = g_re_destroy_on_focus_lost;
        g_re_destroy_on_focus_lost.id = 0u;
        lnv_node_destroy(ui, victim);
    }
}

static void re_on_focus_gained(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(user);
    if (g_re_spawned.id == 0u) {
        LNV_CHECK_OK(lnv_node_create(ui, lnv_node_widget(ui, ev->current), &g_re_spawned));
    }
}

/* Counts the children reachable through the sibling links, so a dangling link shows up as a mismatch
   with lnv_node_child_count. */
static uint32_t re_walk_children(const LnvUi *ui, LnvNode parent)
{
    uint32_t count = 0u;
    LnvNode c = lnv_node_first_child(ui, parent);
    while (c.id != 0u && count < 1000u) {
        if (!lnv_node_is_valid(ui, c)) break;
        count++;
        c = lnv_node_next_sibling(ui, c);
    }
    return count;
}

/* Builds root -> grand (focusable) -> parent -> child (focused). FOCUS_LOST on child destroys
   `parent`; FOCUS_GAINED on grand creates a new node, which reuses the most recently freed slot. */
static void re_build_focus_tree(LnvUi *ui, LnvWidgetClassId re_id, LnvNode *grand, LnvNode *parent, LnvNode *child)
{
    memset(&g_re_destroy_on_focus_lost, 0, sizeof(g_re_destroy_on_focus_lost));
    memset(&g_re_spawned, 0, sizeof(g_re_spawned));
    LNV_REQUIRE(lnv_node_create(ui, re_id, grand) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, re_id, parent) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, re_id, child) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), *grand) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, *grand, *parent) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, *parent, *child) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_bool(ui, *parent, LNV_PROP_FOCUSABLE, false));
    LNV_CHECK_OK(lnv_node_on(ui, *child, LNV_UI_EVENT_FOCUS_LOST, 0u, re_on_focus_lost, NULL, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, *grand, LNV_UI_EVENT_FOCUS_GAINED, 0u, re_on_focus_gained, NULL, NULL));
    re_step(ui, 10 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_focus(ui, *child, LNV_FOCUS_PROGRAM));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), *child));
}

/* [10#3] Destroying a subtree moves focus out of it; the FOCUS_LOST handler destroys the same subtree
   again. The outer lnv_node_destroy must not keep working on the record it no longer owns: before the
   fix it marked the node created by the FOCUS_GAINED handler (same slot) as being destroyed. */
static void test_reentry_destroy_focus_lost(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassId re_id = 0u;
    LnvNode grand = {0u}, parent = {0u}, child = {0u};

    re_reset_globals();
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(re_register(ui, &re_id) == LNV_OK);
    re_build_focus_tree(ui, re_id, &grand, &parent, &child);

    g_re_destroy_on_focus_lost = parent;
    lnv_node_destroy(ui, parent);
    LNV_CHECK(!lnv_node_is_valid(ui, parent));
    LNV_CHECK(!lnv_node_is_valid(ui, child));
    LNV_CHECK_EQ_U64(g_re_fini_calls, 2u);
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), grand));
    LNV_CHECK(g_re_spawned.id != 0u);
    LNV_CHECK(lnv_node_is_valid(ui, g_re_spawned));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, grand), 0u);
    re_step(ui, 20 * LNV_NS_PER_MS);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* [10#3] Moving a subtree to a new parent moves focus out of it; the FOCUS_LOST handler destroys the
   moved node. lnv_node_insert_before must not link the destroyed node into its new parent. */
static void test_reentry_move_focus_lost(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassId re_id = 0u;
    LnvNode grand = {0u}, parent = {0u}, child = {0u}, root;
    LnvResult r;

    re_reset_globals();
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(re_register(ui, &re_id) == LNV_OK);
    root = lnv_ui_root(ui);
    re_build_focus_tree(ui, re_id, &grand, &parent, &child);

    /* Detach parent under a node that is not attached, so focus must leave the subtree. */
    {
        LnvNode holder = {0u};
        LNV_REQUIRE(lnv_node_create(ui, re_id, &holder) == LNV_OK);
        g_re_destroy_on_focus_lost = parent;
        r = lnv_node_append(ui, holder, parent);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_STALE_HANDLE);
        LNV_CHECK(!lnv_node_is_valid(ui, parent));
        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, holder), re_walk_children(ui, holder));
        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, holder), 0u);
        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, grand), 0u);
        lnv_node_destroy(ui, holder);
    }
    LNV_CHECK(lnv_node_is_valid(ui, g_re_spawned));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), re_walk_children(ui, root));
    re_step(ui, 20 * LNV_NS_PER_MS);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* What a handler wants to do with a node that is being destroyed (KI-2204). */
typedef struct ReSave_ {
    int how;
    LnvNode parent, child, to, before, fresh; /* `parent` is destroyed, and `child` is in it and has the focus */
    LnvResult result;
    uint32_t heard;
} ReSave_;

static void re_save_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    ReSave_ *s = (ReSave_ *)user;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LNV_UNUSED(ev);
    if (s->heard++ != 0u) return;
    switch (s->how) {
    case 0: s->result = lnv_node_append(ui, s->to, s->parent); break;
    case 1: s->result = lnv_node_insert_before(ui, s->to, s->parent, s->before); break;
    case 2: s->result = lnv_node_append(ui, s->to, s->child); break;
    case 3: s->result = lnv_node_detach(ui, s->child); break;
    case 4: s->result = lnv_uitree_attach_internal_(ui, s->to, s->parent); break;
    case 5:
        pd.content = s->parent;
        s->result = lnv_ui_open_popup(ui, &pd);
        break;
    default: /* one that is new goes with it, if it is put into it */
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &s->fresh));
        s->result = lnv_node_append(ui, s->child, s->fresh);
        break;
    }
}

/* A node is destroyed, and a handler of FOCUS_LOST puts it, or something in it, somewhere else: it is gone all the same, and nothing
   is left of it there. Before, the new parent had a child that was none, and the UI asked for frames for ever. */
static void test_reentry_destroyed_is_not_saved(void)
{
    int how;
    for (how = 0; how < 7; ++how) {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvWidgetClassId re_id = 0u;
        LnvNode later = {0u};
        ReSave_ s;
        int i;
        memset(&s, 0, sizeof(s));
        s.how = how;
        re_reset_globals();
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
        LNV_REQUIRE(re_register(ui, &re_id) == LNV_OK);
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &s.to));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), s.to));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &s.before));
        LNV_CHECK_OK(lnv_node_append(ui, s.to, s.before));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &s.parent));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), s.parent));
        LNV_CHECK_OK(lnv_node_create(ui, re_id, &s.child));
        LNV_CHECK_OK(lnv_node_append(ui, s.parent, s.child));
        LNV_CHECK_OK(lnv_node_on(ui, s.child, LNV_UI_EVENT_FOCUS_LOST, 0u, re_save_, &s, NULL));
        re_step(ui, 10 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(ui, s.child, LNV_FOCUS_PROGRAM));
        lnv_node_destroy(ui, s.parent);
        LNV_CHECK_EQ_U64(s.heard, 1u);
        LNV_CHECK_EQ_INT(s.result, how < 5 ? LNV_ERR_STALE_HANDLE : LNV_OK); /* 5: a popup is closed with its content */
        LNV_CHECK(!lnv_node_is_valid(ui, s.parent) && !lnv_node_is_valid(ui, s.child) && !lnv_node_is_valid(ui, s.fresh));
        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, s.to), 1u);
        LNV_CHECK_EQ_U64(re_walk_children(ui, s.to), 1u);
        LNV_CHECK_EQ_U64(ui->popups.count, 0u);
        for (i = 0; i < 100 && lnv_ui_needs_frame(ui, NULL); ++i) re_step(ui, (20 + i) * LNV_NS_PER_MS);
        LNV_CHECK(i < 100);
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &later));
        LNV_CHECK_OK(lnv_node_append(ui, s.to, later));
        LNV_CHECK_EQ_U64(re_walk_children(ui, s.to), 2u);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

/* [10#3] lnv_node_detach: same as above without a new parent. */
static void test_reentry_detach_focus_lost(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassId re_id = 0u;
    LnvNode grand = {0u}, parent = {0u}, child = {0u};
    LnvResult r;

    re_reset_globals();
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(re_register(ui, &re_id) == LNV_OK);
    re_build_focus_tree(ui, re_id, &grand, &parent, &child);

    g_re_destroy_on_focus_lost = parent;
    r = lnv_node_detach(ui, parent);
    LNV_CHECK(r == LNV_OK || r == LNV_ERR_STALE_HANDLE);
    LNV_CHECK(!lnv_node_is_valid(ui, parent));
    LNV_CHECK(!lnv_node_is_valid(ui, child));
    LNV_CHECK_EQ_U64(g_re_fini_calls, 2u);
    LNV_CHECK(lnv_node_is_valid(ui, g_re_spawned));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, grand), 0u);
    re_step(ui, 20 * LNV_NS_PER_MS);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static LnvNode g_re_anim_trigger; /* its property_changed starts the animations below */
static LnvNode g_re_anim_targets[64];

static void re_anim_hook(const LnvWidgetSelf *self, LnvPropId prop)
{
    LNV_UNUSED(prop);
    if (g_re_anim_trigger.id != 0u && self->node.id == g_re_anim_trigger.id) {
        /* Start enough animations to force the UI's animation slot array to grow. */
        LnvValue to;
        uint32_t i;
        g_re_anim_trigger.id = 0u;
        memset(&to, 0, sizeof(to));
        to.type = LNV_VALUE_FLOAT;
        to.u.f = 0.25f;
        for (i = 0u; i < 64u; ++i) {
            LNV_CHECK_OK(lnv_node_animate_to(self->ui, g_re_anim_targets[i], LNV_PROP_OPACITY, &to,
                                             1000 * LNV_NS_PER_MS, lnv_easing_preset(LNV_EASE_LINEAR), NULL));
        }
    }
}

/* [28#3] A FILL_FORWARDS animation completes; the property_changed it triggers starts many new
   animations, which grows the animation slot array. The completion handler must not write through
   its old slot pointer afterwards. */
static void test_reentry_anim_complete_grows_slots(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassId re_id = 0u;
    LnvNode trigger = {0u};
    LnvAnimDesc ad;
    uint32_t i;

    re_reset_globals();
    memset(&g_re_anim_trigger, 0, sizeof(g_re_anim_trigger));
    memset(g_re_anim_targets, 0, sizeof(g_re_anim_targets));
    g_re_prop_hook = re_anim_hook;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(re_register(ui, &re_id) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, re_id, &trigger) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), trigger) == LNV_OK);
    for (i = 0u; i < 64u; ++i) {
        LNV_REQUIRE(lnv_node_create(ui, re_id, &g_re_anim_targets[i]) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), g_re_anim_targets[i]) == LNV_OK);
    }
    re_step(ui, 10 * LNV_NS_PER_MS);

    /* from == to: the final frame reports only the completion, not another update. */
    memset(&ad, 0, sizeof(ad));
    ad.size = (uint32_t)sizeof(ad);
    ad.from = lnv_anim_value_f32(0.5f);
    ad.to = lnv_anim_value_f32(0.5f);
    ad.duration_ns = 50 * LNV_NS_PER_MS;
    ad.easing = lnv_easing_preset(LNV_EASE_LINEAR);
    ad.fill_mode = LNV_ANIM_FILL_FORWARDS;
    LNV_CHECK_OK(lnv_node_animate(ui, trigger, LNV_PROP_OPACITY, &ad, NULL));
    re_step(ui, 20 * LNV_NS_PER_MS);

    g_re_anim_trigger = trigger;
    re_step(ui, 100 * LNV_NS_PER_MS);
    LNV_CHECK(g_re_anim_trigger.id == 0u);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, trigger, LNV_PROP_OPACITY), LNV_SOURCE_ANIMATION);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, trigger, LNV_PROP_OPACITY), 0.5f, 1e-5f);
    re_step(ui, 2000 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, g_re_anim_targets[0], LNV_PROP_OPACITY), 1.0f, 1e-5f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct ReOomDestroy {
    LnvTrackingAllocator *tracker;
    LnvNode victim;
    bool ran;
} ReOomDestroy;

static void re_oom_destroy_task(LnvUi *ui, void *user)
{
    ReOomDestroy *d = (ReOomDestroy *)user;
    /* Runs inside lnv_ui_update (a callback), so the destroy is deferred; the queue cannot grow. */
    lnv_tracking_allocator_fail_after(d->tracker, 0);
    lnv_node_destroy(ui, d->victim);
    lnv_tracking_allocator_fail_after(d->tracker, -1);
    d->ran = true;
}

/* [28#26] A deferred destroy whose queue entry cannot be allocated must still be reclaimed at the end of
   the dispatch, not only when the UI is destroyed. */
static void test_reentry_deferred_destroy_oom(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassId re_id = 0u;
    ReOomDestroy d;

    re_reset_globals();
    lnv_tracking_allocator_init(&tracker, NULL);
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(re_register(ui, &re_id) == LNV_OK);
    memset(&d, 0, sizeof(d));
    d.tracker = &tracker;
    LNV_REQUIRE(lnv_node_create(ui, re_id, &d.victim) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), d.victim) == LNV_OK);
    re_step(ui, 10 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_ui_post(ui, re_oom_destroy_task, &d));
    re_step(ui, 20 * LNV_NS_PER_MS);
    LNV_CHECK(d.ran);
    LNV_CHECK(!lnv_node_is_valid(ui, d.victim));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, lnv_ui_root(ui)), 0u);
    LNV_CHECK_EQ_U64(g_re_fini_calls, 1u); /* reclaimed by the update, not by lnv_ui_destroy */

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats stats;
        lnv_tracking_allocator_stats(&tracker, &stats);
        LNV_CHECK_EQ_U64(stats.live_count, 0u);
    }
    lnv_tracking_allocator_destroy(&tracker);
}

/* [KI-098 / 10#11] Dirty flags raised inside Step 5b (PROPERTY_CHANGED) or Step 7 (semantic observer)
   must NOT be wiped by an unconditional `tree_dirty = 0` at the end of lnv_ui_update. */
typedef struct LateDirtyCtx {
    LnvNode target;
    bool fired;
} LateDirtyCtx;

static void late_dirty_prop_handler(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LateDirtyCtx *c = (LateDirtyCtx *)user;
    (void)ev;
    if (!c->fired) {
        c->fired = true;
        LNV_CHECK_OK(lnv_node_set_float(ui, c->target, LNV_PROP_OPACITY, 0.25f));
    }
}

static void late_dirty_sem_observer(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    LateDirtyCtx *c = (LateDirtyCtx *)user;
    (void)events;
    (void)count;
    if (!c->fired) {
        c->fired = true;
        LNV_CHECK_OK(lnv_node_set_float(ui, c->target, LNV_PROP_OPACITY, 0.75f));
    }
}

static void test_update_preserves_dirty_from_late_callbacks(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, src, dst;
    LateDirtyCtx prop_ctx, sem_ctx;
    int64_t t = 16 * LNV_NS_PER_MS;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &src) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &dst) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, src));
    LNV_CHECK_OK(lnv_node_append(ui, root, dst));
    re_step(ui, t);
    t += 16 * LNV_NS_PER_MS;
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    /* Case A: PROPERTY_CHANGED callback (Step 5b) mutates `dst`. */
    memset(&prop_ctx, 0, sizeof(prop_ctx));
    prop_ctx.target = dst;
    LNV_CHECK_OK(lnv_node_on(ui, src, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, late_dirty_prop_handler, &prop_ctx, NULL));
    LNV_CHECK_OK(lnv_node_set_float(ui, src, LNV_PROP_OPACITY, 0.5f));
    re_step(ui, t);
    t += 16 * LNV_NS_PER_MS;
    LNV_CHECK(prop_ctx.fired);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    re_step(ui, t);
    t += 16 * LNV_NS_PER_MS;
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    /* Case B: Semantic observer callback (Step 7) mutates `dst`. */
    memset(&sem_ctx, 0, sizeof(sem_ctx));
    sem_ctx.target = dst;
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, late_dirty_sem_observer, &sem_ctx));
    LNV_CHECK_OK(lnv_node_set_string(ui, src, LNV_PROP_ACCESSIBLE_NAME, "Updated"));
    re_step(ui, t);
    t += 16 * LNV_NS_PER_MS;
    LNV_CHECK(sem_ctx.fired);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    re_step(ui, t);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* [28#28] A custom widget whose init callback destroys itself and returns LNV_OK must cause
   lnv_node_create to return LNV_ERR_STALE_HANDLE with *out_node == {0}. */
static LnvResult self_destroy_init_cb(const LnvWidgetSelf *self)
{
    lnv_node_destroy(self->ui, self->node);
    return LNV_OK;
}

static void test_widget_init_self_destroy_returns_stale(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetCallbacks cbs;
    LnvWidgetClassDesc desc;
    LnvWidgetClassId cid = 0u;
    LnvNode out;
    LnvResult r;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    memset(&cbs, 0, sizeof(cbs));
    cbs.size = (uint32_t)sizeof(cbs);
    cbs.init = self_destroy_init_cb;
    memset(&desc, 0, sizeof(desc));
    desc.size = (uint32_t)sizeof(desc);
    desc.name = "SelfDestroyWidget";
    desc.base = "Node";
    desc.callbacks = &cbs;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &desc, &cid) == LNV_OK);

    out.id = 0xDEADBEEFu;
    r = lnv_node_create(ui, cid, &out);
    LNV_CHECK_EQ_INT(r, LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_U64(out.id, 0u);
    LNV_CHECK(!lnv_node_is_valid(ui, out));

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* [10#17 / 28#28] A widget whose init destroys self->node and returns LNV_OK must not return LNV_OK
   with a stale handle (or read freed node memory). */
static LnvResult qa_self_destroy_init(const LnvWidgetSelf *self)
{
    lnv_node_destroy(self->ui, self->node);
    return LNV_OK;
}

static void test_qa_widget_init_self_destroy_returns_error(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetCallbacks cb;
    LnvWidgetClassDesc wd;
    LnvWidgetClassId cid = 0u;
    LnvNode node = {0x1234u};
    LnvResult r;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.init = qa_self_destroy_init;
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "SelfDestroyWidget";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    wd.callbacks = &cb;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &cid) == LNV_OK);

    r = lnv_node_create(ui, cid, &node);
    LNV_CHECK_EQ_INT(r, LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_U64(node.id, 0u);
    LNV_CHECK(!lnv_node_is_valid(ui, node));

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* [28#36] UI registry / property / semantic query APIs must zero *out_* on failure. */
static void test_qa_out_params_zeroed_on_failure(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassId wid = 999u;
    LnvUiEventType ev_t = 999u;
    LnvPropId pid = 999u;
    LnvPropertyInfo pinfo;
    LnvValue val;
    LnvSemanticInfo sinfo;
    LnvNode fake = {0xdeadbeefu};

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    {
        LnvWidgetClassDesc bad_wd;
        memset(&bad_wd, 0, sizeof(bad_wd));
        LNV_CHECK_EQ_INT(lnv_ui_register_widget(ui, &bad_wd, &wid), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_U64(wid, 0u);
    }

    wid = 999u;
    LNV_CHECK_EQ_INT(lnv_ui_find_widget(ui, "NoSuchWidget", &wid), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_U64(wid, 0u);

    ev_t = 999u;
    LNV_CHECK_EQ_INT(lnv_ui_find_event(ui, "NoSuchEvent", &ev_t), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_U64(ev_t, 0u);

    ev_t = 999u;
    LNV_CHECK_EQ_INT(lnv_ui_register_event(ui, "", LNV_ROUTING_DIRECT, &ev_t), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(ev_t, 0u);

    pid = 999u;
    LNV_CHECK_EQ_INT(lnv_ui_find_property(ui, "NoSuchProp", &pid), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_U64(pid, 0u);

    memset(&pinfo, 0x5A, sizeof(pinfo));
    LNV_CHECK_EQ_INT(lnv_ui_property_info(ui, (LnvPropId)999999u, &pinfo), LNV_ERR_NOT_FOUND);
    LNV_CHECK(pinfo.name == NULL);
    LNV_CHECK_EQ_INT(pinfo.type, LNV_VALUE_NONE);

    memset(&val, 0x5A, sizeof(val));
    LNV_CHECK_EQ_INT(lnv_node_get(ui, fake, LNV_PROP_OPACITY, &val), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(val.type, LNV_VALUE_NONE);

    memset(&sinfo, 0x5A, sizeof(sinfo));
    sinfo.size = (uint32_t)sizeof(sinfo);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_info(ui, lnv_semantic_id_node(fake), &sinfo), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_U64(sinfo.size, (uint32_t)sizeof(sinfo));
    LNV_CHECK(sinfo.base.name == NULL);
    LNV_CHECK_EQ_U64(sinfo.base.role, 0u);

    memset(&sinfo, 0x5A, sizeof(sinfo));
    sinfo.size = (uint32_t)sizeof(sinfo);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_info(ui, lnv_semantic_id_virtual(lnv_ui_root(ui), 77u), &sinfo),
                     LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_U64(sinfo.size, (uint32_t)sizeof(sinfo));
    LNV_CHECK(sinfo.base.name == NULL);
    LNV_CHECK_EQ_U64(sinfo.base.role, 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct WsParentState_ {
    uint32_t magic;
    uint32_t value;
} WsParentState_;

typedef struct WsChildState_ {
    uint64_t different_layout;
} WsChildState_;

static LnvResult ws_parent_init_(const LnvWidgetSelf *self)
{
    WsParentState_ *s = (WsParentState_ *)self->state;
    s->magic = 0x51A7E001u;
    s->value = 42u;
    return LNV_OK;
}

static void ws_parent_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LNV_UNUSED(self); LNV_UNUSED(canvas); LNV_UNUSED(bounds);
}

typedef struct WsWorkerArgs_ {
    LnvUi *ui;
    LnvNode node;
    LnvWidgetClassId cid;
    LnvResult res;
    void *ptr;
} WsWorkerArgs_;

static void ws_worker_fn_(void *arg)
{
    WsWorkerArgs_ *a = (WsWorkerArgs_ *)arg;
    a->ptr = (void *)(uintptr_t)0xDEADu;
    a->res = lnv_node_widget_state(a->ui, a->node, a->cid, &a->ptr);
}

static void test_node_widget_state(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui1 = NULL, *ui2 = NULL;
    LnvWidgetClassDesc pdesc, cdesc, zdesc;
    LnvWidgetClassId pid = 0u, cid = 0u, zid = 0u, pid2 = 0u;
    LnvNode pn = {0u}, cn = {0u}, zn = {0u}, bn = {0u}, pn2 = {0u}, fake = {0x999999u};
    void *out = (void *)(uintptr_t)0xBEEFu;
    WsParentState_ *ps = NULL;
    WsWorkerArgs_ wa;
    LnvThread *th = NULL;

    static const LnvWidgetCallbacks k_p_cb = {
        .size = sizeof(LnvWidgetCallbacks),
        .init = ws_parent_init_,
        .draw = ws_parent_draw_
    };
    static const LnvWidgetCallbacks k_c_cb = {
        .size = sizeof(LnvWidgetCallbacks),
        .draw = ws_parent_draw_
    };

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui1) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui2) == LNV_OK);

    memset(&pdesc, 0, sizeof(pdesc));
    pdesc.size = (uint32_t)sizeof(pdesc);
    pdesc.name = "WsParent";
    pdesc.base = "Control";
    pdesc.callbacks = &k_p_cb;
    pdesc.state_size = sizeof(WsParentState_);
    pdesc.state_align = LNV_ALIGNOF(WsParentState_);
    LNV_REQUIRE(lnv_ui_register_widget(ui1, &pdesc, &pid) == LNV_OK);

    memset(&cdesc, 0, sizeof(cdesc));
    cdesc.size = (uint32_t)sizeof(cdesc);
    cdesc.name = "WsChild";
    cdesc.base = "WsParent";
    cdesc.callbacks = &k_c_cb;
    cdesc.state_size = sizeof(WsChildState_);
    cdesc.state_align = LNV_ALIGNOF(WsChildState_);
    LNV_CHECK_EQ_INT(lnv_ui_register_widget(ui1, &cdesc, &cid), LNV_ERR_INVALID_ARGUMENT); /* `init` of the base would get that state */
    cdesc.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    LNV_REQUIRE(lnv_ui_register_widget(ui1, &cdesc, &cid) == LNV_OK);

    memset(&zdesc, 0, sizeof(zdesc));
    zdesc.size = (uint32_t)sizeof(zdesc);
    zdesc.name = "WsZero";
    zdesc.base = "Control";
    zdesc.callbacks = &k_c_cb;
    LNV_REQUIRE(lnv_ui_register_widget(ui1, &zdesc, &zid) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui1, pid, &pn) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui1, cid, &cn) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui1, zid, &zn) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui1, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui1, LNV_WIDGET_PANEL, &bn) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget(ui2, &pdesc, &pid2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui2, pid2, &pn2) == LNV_OK);
    (void)pn2;

    /* Argument validation (always zeroes *out_state on failure). */
    LNV_CHECK_EQ_INT(lnv_node_widget_state(NULL, pn, pid, &out), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(out == NULL);
    out = (void *)(uintptr_t)0xBEEFu;
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui1, pn, 0u, &out), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(out == NULL);
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui1, pn, pid, NULL), LNV_ERR_INVALID_ARGUMENT);

    /* Exact match succeeds and exposes initialized state. */
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui1, pn, pid, &out), LNV_OK);
    LNV_REQUIRE(out != NULL);
    ps = (WsParentState_ *)out;
    LNV_CHECK_EQ_U64(ps->magic, 0x51A7E001u);
    LNV_CHECK_EQ_U64(ps->value, 42u);
    ps->value = 99u;
    out = NULL;
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui1, pn, pid, &out), LNV_OK);
    LNV_CHECK_EQ_U64(((WsParentState_ *)out)->value, 99u);

    /* Built-in widget class IDs MUST be rejected (RFC-0023 §12.6 errata). */
    out = (void *)(uintptr_t)0xBEEFu;
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui1, bn, LNV_WIDGET_PANEL, &out), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(out == NULL);
    out = (void *)(uintptr_t)0xBEEFu;
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui1, bn, pid, &out), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(out == NULL);

    /* Non-existent custom class ID MUST be rejected. */
    out = (void *)(uintptr_t)0xBEEFu;
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui1, pn, LNV_UI_CUSTOM_ID_FIRST + 0x9999u, &out),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(out == NULL);

    /* A class that extends another one has the state of both, each for itself. */
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui1, cn, pid, &out), LNV_OK);
    LNV_REQUIRE(out != NULL);
    LNV_CHECK_EQ_U64(((WsParentState_ *)out)->value, 42u);
    ps = (WsParentState_ *)out;
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui1, cn, cid, &out), LNV_OK);
    LNV_CHECK(out != NULL && (char *)out >= (char *)(ps + 1));
    /* Not the other way round. */
    lnv_context_clear_error(ctx);
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui1, pn, cid, &out), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(out == NULL);
    LNV_CHECK(lnv_context_last_error(ctx)[0] != '\0');

    /* Zero-sized state class returns LNV_OK with NULL pointer. */
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui1, zn, zid, &out), LNV_OK);
    LNV_CHECK(out == NULL);

    /* Stale, cross-UI (with a valid node already allocated in ui2), and destroyed handles return STALE_HANDLE. */
    out = (void *)(uintptr_t)0xBEEFu;
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui1, fake, pid, &out), LNV_ERR_STALE_HANDLE);
    LNV_CHECK(out == NULL);
    out = (void *)(uintptr_t)0xBEEFu;
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui2, pn, pid2, &out), LNV_ERR_STALE_HANDLE);
    LNV_CHECK(out == NULL);

    /* Wrong-thread call returns WRONG_THREAD and clears *out_state. */
    memset(&wa, 0, sizeof(wa));
    wa.ui = ui1;
    wa.node = pn;
    wa.cid = pid;
    LNV_REQUIRE(lnv_thread_create(NULL, ws_worker_fn_, &wa, "ws_worker", &th) == LNV_OK);
    lnv_thread_join(th);
    LNV_CHECK_EQ_INT(wa.res, LNV_ERR_WRONG_THREAD);
    LNV_CHECK(wa.ptr == NULL);

    lnv_node_destroy(ui1, pn);
    out = (void *)(uintptr_t)0xBEEFu;
    LNV_CHECK_EQ_INT(lnv_node_widget_state(ui1, pn, pid, &out), LNV_ERR_STALE_HANDLE);
    LNV_CHECK(out == NULL);

    lnv_ui_destroy(ui2);
    lnv_ui_destroy(ui1);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Binding regression tests: borrowed values and selective echo suppression ============== */

typedef struct BorrowTrimCtx_ {
    uint32_t calls;
} BorrowTrimCtx_;

static void borrow_trim_on_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    size_t len = 0u;
    const char *s = lnv_node_get_string(ui, ev->target, LNV_PROP_TEXT, &len);
    BorrowTrimCtx_ *tc = (BorrowTrimCtx_ *)user;
    tc->calls++;
    if (len > 0u && s[len - 1u] == ' ') {
        while (len > 0u && s[len - 1u] == ' ') len--;
        LNV_CHECK_OK(lnv_node_set_string_n(ui, ev->target, LNV_PROP_TEXT, s, len));
    }
}

static void test_bind_set_from_borrowed_text(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvNode tf = {0u};
    LnvValue v;
    LnvEvent ev;
    BorrowTrimCtx_ tc;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    memset(&tc, 0, sizeof(tc));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);

    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = "";
    LNV_CHECK_OK(lnv_store_set(st, "name", &v));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), tf) == LNV_OK);
    bd.path = "name";
    bd.model = lnv_store_model(st);
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(ui, tf, LNV_PROP_TEXT, &bd, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, tf, LNV_UI_EVENT_VALUE_CHANGED, 0u, borrow_trim_on_change_, &tc, NULL));

    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = 20 * LNV_NS_PER_MS;
    ev.u.text.text = "a user name with a trailing blank ";
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_CHECK(tc.calls > 0u);
    LNV_CHECK_OK(lnv_store_get(st, "name", &v));
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_STRING);
    LNV_CHECK_EQ_U64((uint64_t)v.u.str.len, strlen("a user name with a trailing blank"));
    LNV_CHECK(memcmp(v.u.str.ptr, "a user name with a trailing blank", v.u.str.len) == 0);

    lnv_ui_destroy(ui);
    lnv_store_destroy(st);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_bind_set_from_borrowed_brush(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvNode p = {0u};
    LnvValue v;
    LnvGradientStop stops[2];
    LnvBindingDesc bd = lnv_binding_desc_default();

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);

    memset(stops, 0, sizeof(stops));
    stops[0].color = lnv_color8(255u, 0u, 0u, 255u);
    stops[1].offset = 1.0f;
    stops[1].color = lnv_color8(0u, 0u, 255u, 255u);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush.kind = LNV_PAINT_LINEAR_GRADIENT;
    v.u.brush.p1 = lnv_vec2(1.0f, 0.0f);
    v.u.brush.stops = stops;
    v.u.brush.stop_count = 2u;
    LNV_CHECK_OK(lnv_store_set(st, "fill", &v));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), p) == LNV_OK);
    bd.path = "fill";
    bd.model = lnv_store_model(st);
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(ui, p, LNV_PROP_BACKGROUND, &bd, NULL));

    LNV_CHECK_OK(lnv_node_get(ui, p, LNV_PROP_BACKGROUND, &v));
    v.u.brush.p1 = lnv_vec2(0.0f, 1.0f);
    LNV_CHECK_OK(lnv_node_set(ui, p, LNV_PROP_BACKGROUND, &v));

    LNV_CHECK_OK(lnv_store_get(st, "fill", &v));
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_BRUSH);
    LNV_CHECK_NEAR(v.u.brush.p1.y, 1.0f, 1e-4f);
    LNV_CHECK_EQ_U64(v.u.brush.stop_count, 2u);

    lnv_ui_destroy(ui);
    lnv_store_destroy(st);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static LnvNode g_linked_target_ = {0u};

static void linked_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    if (prop == LNV_PROP_OPACITY && g_linked_target_.id != 0u) {
        LNV_CHECK_OK(lnv_node_set_float(self->ui, g_linked_target_, LNV_PROP_OPACITY, 0.25f));
    }
}

static void test_bind_write_back_other_prop_during_apply(void)
{
    static LnvWidgetCallbacks cb;
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvWidgetClassDesc d;
    LnvWidgetClassId id = 0u;
    LnvNode a = {0u}, b = {0u};
    LnvValue v;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    cb = lnv_widget_callbacks_init();
    cb.property_changed = linked_prop_changed_;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "LinkedOpacityWidget";
    d.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &id));

    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = 1.0f;
    LNV_CHECK_OK(lnv_store_set(st, "a", &v));
    LNV_CHECK_OK(lnv_store_set(st, "b", &v));

    LNV_REQUIRE(lnv_node_create(ui, id, &a) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &b) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), a));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), b));
    bd.model = lnv_store_model(st);
    bd.mode = LNV_BINDING_TWO_WAY;
    bd.path = "a";
    LNV_CHECK_OK(lnv_node_bind(ui, a, LNV_PROP_OPACITY, &bd, NULL));
    bd.path = "b";
    LNV_CHECK_OK(lnv_node_bind(ui, b, LNV_PROP_OPACITY, &bd, NULL));

    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    g_linked_target_ = b;
    v.u.f = 0.5f;
    LNV_CHECK_OK(lnv_store_set(st, "a", &v));
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    g_linked_target_.id = 0u;

    LNV_CHECK_NEAR(lnv_node_get_float(ui, b, LNV_PROP_OPACITY), 0.25f, 1e-3f);
    LNV_CHECK_OK(lnv_store_get(st, "b", &v));
    LNV_CHECK_NEAR(v.u.f, 0.25f, 1e-3f);

    lnv_ui_destroy(ui);
    lnv_store_destroy(st);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Registry stability across callback growth & enum limit (#4, #10, #11 mem, #12) ========= */

static uint32_t g_cb_reg_seq_ = 0u;
static int g_cb_reg_where_ = 0; /* 1=init, 2=init+destroy, 3=fini, 4=measure, 5=arrange, 6=vchildren, 7=event, 8=prop */
static bool g_cb_reg_done_ = false;
static uint32_t g_cb_reg_ok_ = 0u;

static uint32_t register_filler_classes_(LnvUi *ui, uint32_t n)
{
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    uint32_t i, ok = 0u;
    for (i = 0u; i < n; ++i) {
        char name[32];
        LnvWidgetClassDesc d;
        LnvWidgetClassId id = 0u;
        memset(&d, 0, sizeof(d));
        (void)snprintf(name, sizeof(name), "GrowthClass%u", (unsigned)g_cb_reg_seq_++);
        d.size = (uint32_t)sizeof(d);
        d.name = name;
        d.content = LNV_CONTENT_MULTIPLE;
        d.callbacks = &cb;
        if (lnv_ui_register_widget(ui, &d, &id) == LNV_OK) ok++;
    }
    return ok;
}

static void cb_reg_here_(LnvUi *ui, int where)
{
    if (g_cb_reg_where_ != where || g_cb_reg_done_) return;
    g_cb_reg_done_ = true;
    g_cb_reg_ok_ = register_filler_classes_(ui, 200u);
}

static LnvResult cb_reg_init_(const LnvWidgetSelf *self)
{
    cb_reg_here_(self->ui, 1);
    if (g_cb_reg_where_ == 2 && !g_cb_reg_done_) {
        cb_reg_here_(self->ui, 2);
        lnv_node_destroy(self->ui, self->node);
    }
    return LNV_OK;
}
static void cb_reg_fini_(const LnvWidgetSelf *self) { cb_reg_here_(self->ui, 3); }
static LnvMeasureResult cb_reg_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult m;
    LNV_UNUSED(c);
    cb_reg_here_(self->ui, 4);
    m.size = lnv_vec2(40.0f, 20.0f);
    m.baseline = NAN;
    return m;
}
static void cb_reg_arrange_(const LnvWidgetSelf *self, LnvRect r)
{
    LNV_UNUSED(r);
    cb_reg_here_(self->ui, 5);
}
static uint32_t cb_reg_vchildren_(const LnvWidgetSelf *self, uint32_t *out, uint32_t max)
{
    if (out == NULL) cb_reg_here_(self->ui, 6);
    if (out != NULL && max > 0u) out[0] = 1u;
    return 1u;
}
static bool cb_reg_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    cb_reg_here_(self->ui, 7);
    return false;
}
static void cb_reg_prop_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LNV_UNUSED(prop);
    cb_reg_here_(self->ui, 8);
}
static void cb_reg_sem_noop_(LnvUi *ui, const LnvSemanticEvent *ev, uint32_t cnt, void *u)
{
    LNV_UNUSED(ui); LNV_UNUSED(ev); LNV_UNUSED(cnt); LNV_UNUSED(u);
}

static void test_registry_stable_pointers_in_callbacks(void)
{
    static const int k_modes[] = {1, 2, 3, 4, 5, 6, 7, 8};
    size_t mi;
    for (mi = 0u; mi < sizeof(k_modes) / sizeof(k_modes[0]); ++mi) {
        int where = k_modes[mi];
        static LnvWidgetCallbacks cb;
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvWidgetClassDesc d;
        LnvWidgetClassId id = 0u;
        LnvNode wrap = {0u}, n = {0u};
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvResult r;
        LnvEvent ev;

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        cb = lnv_widget_callbacks_init();
        cb.init = cb_reg_init_;
        cb.fini = cb_reg_fini_;
        cb.measure = cb_reg_measure_;
        cb.arrange = cb_reg_arrange_;
        cb.event = cb_reg_event_;
        cb.property_changed = cb_reg_prop_;
        cb.semantic_virtual_children = cb_reg_vchildren_;
        memset(&d, 0, sizeof(d));
        d.size = (uint32_t)sizeof(d);
        d.name = "CbGrowthWidget";
        d.content = LNV_CONTENT_NONE;
        d.callbacks = &cb;
        d.focusable = true;
        d.state_size = 32u;
        d.state_align = 8u;
        g_cb_reg_where_ = 0;
        g_cb_reg_done_ = false;
        g_cb_reg_ok_ = 0u;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &d, &id) == LNV_OK);
        if (where == 6) LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, cb_reg_sem_noop_, NULL));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &wrap) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), wrap));
        if (where != 6) g_cb_reg_where_ = where;
        r = lnv_node_create(ui, id, &n);
        if (where == 2) {
            LNV_CHECK_EQ_INT(r, LNV_ERR_STALE_HANDLE);
        } else {
            LNV_CHECK_OK(r);
            LNV_CHECK_OK(lnv_node_append(ui, wrap, n));
            fi.width = 400.0f; fi.height = 300.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_OPACITY, 0.5f));
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_DOWN;
            ev.timestamp_ns = 20 * LNV_NS_PER_MS;
            ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
            ev.u.pointer.button = LNV_BUTTON_LEFT;
            ev.u.pointer.clicks = 1u;
            ev.u.pointer.x = 5.0f;
            ev.u.pointer.y = 5.0f;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            fi.time_ns = 32 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            g_cb_reg_where_ = where;
            lnv_node_destroy(ui, n);
            fi.time_ns = 48 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
        }
        LNV_CHECK(g_cb_reg_done_);
        LNV_CHECK_EQ_U64(g_cb_reg_ok_, 200u);
        g_cb_reg_where_ = 0;
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

static void test_registry_enum_value_name_limit(void)
{
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvPropertyDesc pd;
    LnvWidgetClassDesc d;
    LnvWidgetClassId id = 0u;
    const char *dummy = "a";

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    memset(&pd, 0, sizeof(pd));
    pd.name = "hugeEnum";
    pd.type = LNV_VALUE_ENUM;
    pd.value_names = &dummy;
    pd.value_name_count = 1025u;
    pd.default_value.type = LNV_VALUE_ENUM;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "HugeEnumWidget";
    d.properties = &pd;
    d.property_count = 1u;
    d.callbacks = &cb;
    LNV_CHECK_EQ_INT(lnv_ui_register_widget(ui, &d, &id), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(id, 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Failed rebind (#18), binding flush cycle cap (#6), and class default hot cache (X1) === */

static LnvResult no_sub_get_(LnvModel *m, const char *path, LnvValue *out)
{
    LNV_UNUSED(m); LNV_UNUSED(path); LNV_UNUSED(out);
    return LNV_ERR_NOT_FOUND;
}

static LnvResult failing_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *tok)
{
    LNV_UNUSED(m); LNV_UNUSED(path); LNV_UNUSED(fn); LNV_UNUSED(user); LNV_UNUSED(tok);
    return LNV_ERR_IO;
}
static void failing_unsub_(LnvModel *m, uint64_t tok) { LNV_UNUSED(m); LNV_UNUSED(tok); }

static void test_bind_failed_rebind_keeps_old(void)
{
    static const LnvModelVtbl vt = {(uint32_t)sizeof(LnvModelVtbl), no_sub_get_, NULL, NULL, NULL};
    static const LnvModelVtbl vt_fail = {(uint32_t)sizeof(LnvModelVtbl), no_sub_get_, NULL, failing_sub_, failing_unsub_};
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvModel bad;
    LnvNode a = {0u};
    LnvValue v;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    memset(&bad, 0, sizeof(bad));
    bad.vtbl = &vt;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = 1.0f;
    LNV_CHECK_OK(lnv_store_set(st, "a", &v));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &a) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), a));
    bd.path = "a";
    bd.model = lnv_store_model(st);
    LNV_CHECK_OK(lnv_node_bind(ui, a, LNV_PROP_OPACITY, &bd, NULL));

    bd.model = &bad;
    LNV_CHECK_EQ_INT(lnv_node_bind(ui, a, LNV_PROP_OPACITY, &bd, NULL), LNV_ERR_INVALID_ARGUMENT);
    bad.vtbl = &vt_fail;
    LNV_CHECK_EQ_INT(lnv_node_bind(ui, a, LNV_PROP_OPACITY, &bd, NULL), LNV_ERR_IO);
    v.u.f = 0.5f;
    LNV_CHECK_OK(lnv_store_set(st, "a", &v));
    fi.width = 400.0f; fi.height = 300.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, a, LNV_PROP_OPACITY), 0.5f, 1e-3f);

    lnv_ui_destroy(ui);
    lnv_store_destroy(st);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct CycleEchoModel_ {
    LnvModel base;
    LnvModelChangedFn fn;
    void *fn_user;
    uint32_t gets;
    uint32_t limit;
} CycleEchoModel_;

static LnvResult cem_get_(LnvModel *m, const char *path, LnvValue *out)
{
    CycleEchoModel_ *e = (CycleEchoModel_ *)m;
    e->gets++;
    out->type = LNV_VALUE_FLOAT;
    out->u.f = (e->gets & 1u) != 0u ? 0.25f : 0.75f;
    if (e->fn != NULL && e->gets < e->limit) e->fn(e->fn_user, path);
    return LNV_OK;
}
static LnvResult cem_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *tok)
{
    CycleEchoModel_ *e = (CycleEchoModel_ *)m;
    LNV_UNUSED(path);
    e->fn = fn;
    e->fn_user = user;
    *tok = 1u;
    return LNV_OK;
}
static void cem_unsub_(LnvModel *m, uint64_t tok)
{
    LNV_UNUSED(tok);
    ((CycleEchoModel_ *)m)->fn = NULL;
}
static const LnvModelVtbl g_cem_vtbl_ = {(uint32_t)sizeof(LnvModelVtbl), cem_get_, NULL, cem_sub_, cem_unsub_};

static void test_bind_flush_caps_nonconverging_cycle(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode p = {0u};
    CycleEchoModel_ m;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    memset(&m, 0, sizeof(m));
    m.base.vtbl = &g_cem_vtbl_;
    m.limit = 200000u;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), p));
    bd.path = "cycle.opacity";
    bd.model = &m.base;
    LNV_CHECK_OK(lnv_node_bind(ui, p, LNV_PROP_OPACITY, &bd, NULL));

    fi.width = 400.0f; fi.height = 300.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK(m.gets < 1000u);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_class_default_updates_hot_layout_cache(void)
{
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvPropertyDesc pd;
    LnvWidgetClassDesc d;
    LnvWidgetClassId id = 0u;
    LnvNode a = {0u};
    const LnvUiNode_ *n;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    memset(&pd, 0, sizeof(pd));
    pd.name = "clip";
    pd.type = LNV_VALUE_BOOL;
    pd.flags = lnv_uireg_prop_by_id_(ui, LNV_PROP_CLIP)->flags;
    pd.default_value.type = LNV_VALUE_BOOL;
    pd.default_value.u.b = true;
    pd.min_value = -INFINITY;
    pd.max_value = INFINITY;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "ClipByDefaultWidget";
    d.properties = &pd;
    d.property_count = 1u;
    d.callbacks = &cb;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &d, &id) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, id, &a) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), a));
    fi.width = 400.0f; fi.height = 300.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    n = lnv_ui_get_node_(ui, a);
    LNV_REQUIRE(n != NULL);
    LNV_CHECK(lnv_node_get_bool(ui, a, LNV_PROP_CLIP));
    LNV_CHECK((n->layout_cache.flags & LNV_UI_HOT_FLAG_CLIP) != 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Animation cancel/bad-replace (#20), layout immutability (#11), grid track cap (#22) ==== */

typedef struct AnimPropRec_ {
    uint32_t events;
    float last_new;
} AnimPropRec_;

static void anim_prop_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    AnimPropRec_ *r = (AnimPropRec_ *)user;
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    LNV_UNUSED(ui);
    if (a->property != LNV_PROP_OPACITY) return;
    r->events++;
    r->last_new = a->new_value.u.f;
}

static LnvAnimDesc anim_test_desc_(int64_t dur_ns)
{
    LnvAnimDesc d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.from.type = LNV_ANIM_VALUE_FLOAT;
    d.from.v.f32 = 1.0f;
    d.to.type = LNV_ANIM_VALUE_FLOAT;
    d.to.v.f32 = 0.2f;
    d.duration_ns = dur_ns;
    d.easing = lnv_easing_preset(LNV_EASE_LINEAR);
    d.fill_mode = LNV_ANIM_FILL_NONE;
    return d;
}

static void test_anim_cancel_emits_prop_changed(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode p = {0u};
    LnvAnim an = {0u};
    LnvAnimDesc d = anim_test_desc_(100 * LNV_NS_PER_MS);
    AnimPropRec_ rec;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    int64_t t;

    memset(&rec, 0, sizeof(rec));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), p));
    LNV_CHECK_OK(lnv_node_on(ui, p, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, anim_prop_cb_, &rec, NULL));

    fi.width = 400.0f; fi.height = 300.0f; fi.content_scale = 1.0f; fi.time_ns = 0;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_animate(ui, p, LNV_PROP_OPACITY, &d, &an));
    for (t = 16; t <= 64; t += 16) {
        fi.time_ns = t * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
    }
    LNV_CHECK_OK(lnv_anim_cancel(lnv_ui_anim_driver(ui), an));
    for (; t <= 240; t += 16) {
        fi.time_ns = t * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
    }
    LNV_CHECK(rec.events > 0u);
    LNV_CHECK_NEAR(rec.last_new, lnv_node_get_float(ui, p, LNV_PROP_OPACITY), 1e-3f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_anim_bad_replace_keeps_old(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode p = {0u};
    LnvAnim an = {0u}, an2 = {0u};
    LnvAnimDesc d = anim_test_desc_(100 * LNV_NS_PER_MS);
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), p));

    fi.width = 400.0f; fi.height = 300.0f; fi.content_scale = 1.0f; fi.time_ns = 0;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_animate(ui, p, LNV_PROP_OPACITY, &d, &an));
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    fi.time_ns = 48 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    d.duration_ns = -5;
    LNV_CHECK(lnv_node_animate(ui, p, LNV_PROP_OPACITY, &d, &an2) != LNV_OK);
    LNV_CHECK_EQ_U64(ui->active_anim_count, 1u);
    fi.time_ns = 64 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK(lnv_node_get_float(ui, p, LNV_PROP_OPACITY) < 0.9f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static LnvResult g_meas_set_res_ = LNV_OK, g_meas_anim_res_ = LNV_OK, g_meas_reg_res_ = LNV_OK;

static LnvMeasureResult immut_measure_cb_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult m;
    LnvValue to;
    LnvUiEventType et = 0u;
    LNV_UNUSED(c);
    memset(&to, 0, sizeof(to));
    to.type = LNV_VALUE_FLOAT;
    to.u.f = 0.5f;
    g_meas_set_res_ = lnv_node_set(self->ui, self->node, LNV_PROP_OPACITY, &to);
    g_meas_anim_res_ = lnv_node_animate_to(self->ui, self->node, LNV_PROP_OPACITY, &to, 1000,
                                           lnv_easing_preset(LNV_EASE_STANDARD), NULL);
    g_meas_reg_res_ = lnv_ui_register_event(self->ui, "onFromMeasureCheck", LNV_ROUTING_BUBBLE, &et);
    m.size = lnv_vec2(10.0f, 10.0f);
    m.baseline = NAN;
    return m;
}

static void test_anim_rejected_inside_measure(void)
{
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassDesc d;
    LnvWidgetClassId id = 0u;
    LnvNode n = {0u};
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    cb.measure = immut_measure_cb_;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "MeasureMutateProbeWidget";
    d.callbacks = &cb;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &d, &id) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, id, &n) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), n));

    fi.width = 400.0f; fi.height = 300.0f; fi.content_scale = 1.0f; fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_INT(g_meas_set_res_, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(g_meas_anim_res_, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(g_meas_reg_res_, LNV_OK);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_grid_tracks_limit_exceeded(void)
{
    static LnvGridTrack tracks[300000];
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode g = {0u};
    LnvValue v;
    uint32_t i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_GRID, &g) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), g));
    for (i = 0u; i < 300000u; ++i) {
        tracks[i].size = lnv_length_dp(1.0f);
        tracks[i].min_size = 0.0f;
        tracks[i].max_size = INFINITY;
        tracks[i].shared_group = NULL;
    }
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_TRACKS;
    v.u.tracks.items = tracks;
    v.u.tracks.count = 300000u;
    LNV_CHECK_EQ_INT(lnv_node_set(ui, g, LNV_PROP_ROWS, &v), LNV_ERR_LIMIT_EXCEEDED);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* KI-2109: Destroying a focused Button whose FOCUS_LOST handler tries to re-append it
 * (directly, to another parent, or after detach) must reject with STALE_HANDLE and leave
 * clean sibling chains and settled styles (fixed by KI-2204, commit a1b63c7ca). */
typedef struct Ki2109Ctx_ {
    int mode;
    LnvNode parent;
    LnvNode other_parent;
    LnvNode button;
    LnvResult detach_res;
    LnvResult append_res;
    uint32_t heard;
} Ki2109Ctx_;

static void ki2109_focus_lost_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Ki2109Ctx_ *c = (Ki2109Ctx_ *)user;
    LNV_UNUSED(ev);
    if (c->heard++ != 0u) return;
    if (c->mode == 0) {
        c->append_res = lnv_node_append(ui, c->parent, c->button);
    } else if (c->mode == 1) {
        c->append_res = lnv_node_append(ui, c->other_parent, c->button);
    } else {
        c->detach_res = lnv_node_detach(ui, c->button);
        c->append_res = lnv_node_append(ui, c->parent, c->button);
    }
}

static void test_ki2109_reappend_self_in_focus_lost(void)
{
    int mode;
    for (mode = 0; mode < 3; ++mode) {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvNode sib = {0u};
        Ki2109Ctx_ c;
        LnvValue v;
        int i;

        memset(&c, 0, sizeof(c));
        c.mode = mode;
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &c.parent));
        LNV_CHECK_OK(lnv_node_set_float(ui, c.parent, LNV_PROP_FONT_SIZE, 20.0f));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), c.parent));

        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &c.other_parent));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), c.other_parent));

        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &c.button));
        LNV_CHECK_OK(lnv_node_append(ui, c.parent, c.button));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &sib));
        LNV_CHECK_OK(lnv_node_append(ui, c.parent, sib));

        LNV_CHECK_OK(lnv_node_on(ui, c.button, LNV_UI_EVENT_FOCUS_LOST, 0u, ki2109_focus_lost_, &c, NULL));
        re_step(ui, 10 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_focus(ui, c.button, LNV_FOCUS_PROGRAM));

        lnv_node_destroy(ui, c.button);

        LNV_CHECK_EQ_U64(c.heard, 1u);
        LNV_CHECK_EQ_INT(c.append_res, LNV_ERR_STALE_HANDLE);
        if (mode == 2) LNV_CHECK_EQ_INT(c.detach_res, LNV_ERR_STALE_HANDLE);
        LNV_CHECK(!lnv_node_is_valid(ui, c.button));
        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, c.parent), 1u);
        LNV_CHECK_EQ_U64(re_walk_children(ui, c.parent), 1u);
        LNV_CHECK_EQ_U64(lnv_node_first_child(ui, c.parent).id, sib.id);
        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, c.other_parent), 0u);
        LNV_CHECK_EQ_U64(re_walk_children(ui, c.other_parent), 0u);

        for (i = 0; i < 20 && lnv_ui_needs_frame(ui, NULL); ++i) re_step(ui, (20 + i) * LNV_NS_PER_MS);
        LNV_CHECK(i < 20);
        memset(&v, 0, sizeof(v));
        LNV_CHECK_OK(lnv_node_get(ui, sib, LNV_PROP_FONT_SIZE, &v));
        LNV_CHECK_NEAR(v.u.f, 20.0f, 0.01f);

        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

LNV_TEST_SUITE(ui_core) = {
    {"ui.core.lifecycle_and_threads", test_lifecycle_and_threads},
    {"ui.core.registry_and_callbacks", test_registry_and_callbacks},
    {"ui.core.register_widget_oom_sweep", test_register_widget_oom_sweep},
    {"ui.core.widget_init_failure_undoes_init", test_widget_init_failure_undoes_init},
    {"ui.core.widget_init_self_destroy_returns_stale", test_widget_init_self_destroy_returns_stale},
    {"ui.core.update_preserves_dirty_from_late_callbacks", test_update_preserves_dirty_from_late_callbacks},
    {"ui.core.node_tree", test_node_tree},
    {"ui.core.property_system", test_property_system},
    {"ui.core.animation_and_zero_alloc", test_animation_layer_and_zero_alloc},
    {"ui.core.randomized_tree_ops", test_randomized_tree_ops},
    {"ui.core.compact_storage_10k_nodes", test_compact_storage_10k_nodes},
    {"ui.core.new_strings_keep_memory", test_new_strings_keep_memory},
    {"ui.core.reentry_style_prop_changed_destroy", test_reentry_style_prop_changed_destroy},
    {"ui.core.reentry_set_prop_changed_destroy", test_reentry_set_prop_changed_destroy},
    {"ui.core.reentry_destroy_focus_lost", test_reentry_destroy_focus_lost},
    {"ui.core.reentry_move_focus_lost", test_reentry_move_focus_lost},
    {"ui.core.reentry_destroyed_is_not_saved", test_reentry_destroyed_is_not_saved},
    {"ui.core.reentry_detach_focus_lost", test_reentry_detach_focus_lost},
    {"ui.core.reentry_anim_complete_grows_slots", test_reentry_anim_complete_grows_slots},
    {"ui.core.reentry_deferred_destroy_oom", test_reentry_deferred_destroy_oom},
    {"ui.core.qa_widget_init_self_destroy_returns_error", test_qa_widget_init_self_destroy_returns_error},
    {"ui.core.qa_out_params_zeroed_on_failure", test_qa_out_params_zeroed_on_failure},
    {"ui.core.node_widget_state", test_node_widget_state},
    {"ui.core.bind_set_from_borrowed_text", test_bind_set_from_borrowed_text},
    {"ui.core.bind_set_from_borrowed_brush", test_bind_set_from_borrowed_brush},
    {"ui.core.bind_write_back_other_prop_during_apply", test_bind_write_back_other_prop_during_apply},
    {"ui.core.registry_stable_pointers_in_callbacks", test_registry_stable_pointers_in_callbacks},
    {"ui.core.registry_enum_value_name_limit", test_registry_enum_value_name_limit},
    {"ui.core.bind_failed_rebind_keeps_old", test_bind_failed_rebind_keeps_old},
    {"ui.core.bind_flush_caps_nonconverging_cycle", test_bind_flush_caps_nonconverging_cycle},
    {"ui.core.class_default_updates_hot_layout_cache", test_class_default_updates_hot_layout_cache},
    {"ui.core.anim_cancel_emits_prop_changed", test_anim_cancel_emits_prop_changed},
    {"ui.core.anim_bad_replace_keeps_old", test_anim_bad_replace_keeps_old},
    {"ui.core.anim_rejected_inside_measure", test_anim_rejected_inside_measure},
    {"ui.core.grid_tracks_limit_exceeded", test_grid_tracks_limit_exceeded},
    {"ui.core.ki2109_reappend_self_in_focus_lost", test_ki2109_reappend_self_in_focus_lost},
};
LNV_TEST_SUITE_COUNT(ui_core);
