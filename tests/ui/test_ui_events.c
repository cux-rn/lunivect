/*
 * Lunivect UI events, hit-testing, pointer capture, gestures, focus, commands, IME & timers tests
 * (T2-UI-01 PR 4/5, RFC-0011 §2, §6.2, §7, §14).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

#include <lunivect/ui.h>
#include <lunivect/ui_custom.h>
#include <lunivect/ui_drag.h>
#include <lunivect/ui_pro.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Counting Allocator ===================================================================== */

typedef struct EvCountAlloc {
    uint64_t allocs;
    uint64_t reallocs;
    uint64_t frees;
    uint64_t live_bytes;
} EvCountAlloc;

static void *ev_alloc(void *user, size_t size, size_t align)
{
    EvCountAlloc *s = (EvCountAlloc *)user;
    void *p = lnv_default_allocator()->alloc(NULL, size, align);
    if (p != NULL) {
        s->allocs++;
        s->live_bytes += size;
    }
    return p;
}

static void *ev_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    EvCountAlloc *s = (EvCountAlloc *)user;
    void *p = lnv_default_allocator()->realloc(NULL, ptr, old_size, new_size, align);
    if (p != NULL) {
        s->reallocs++;
        s->live_bytes = s->live_bytes - old_size + new_size;
    }
    return p;
}

static void ev_free(void *user, void *ptr, size_t size, size_t align)
{
    EvCountAlloc *s = (EvCountAlloc *)user;
    if (ptr != NULL) {
        s->frees++;
        s->live_bytes -= size;
    }
    lnv_default_allocator()->free(NULL, ptr, size, align);
}

/* ==== Host Services Stub ===================================================================== */

typedef struct EvHostRecorder {
    uint32_t cursor_calls;
    LnvSystemCursor last_cursor;
    uint32_t text_input_calls;
    bool last_text_input_enabled;
    LnvRect last_caret;
} EvHostRecorder;

static LnvResult host_set_cursor(void *user, LnvSystemCursor cursor)
{
    EvHostRecorder *h = (EvHostRecorder *)user;
    h->cursor_calls++;
    h->last_cursor = cursor;
    return LNV_OK;
}

static LnvResult host_set_text_input(void *user, bool enabled, LnvRect caret)
{
    EvHostRecorder *h = (EvHostRecorder *)user;
    h->text_input_calls++;
    h->last_text_input_enabled = enabled;
    h->last_caret = caret;
    return LNV_OK;
}

static void step_frame(LnvUi *ui, float w, float h, int64_t time_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static LnvEvent make_ptr_ev(LnvEventType type, uint64_t ptr_id, LnvPointerType ptype, LnvPointerButton btn,
                            uint32_t clicks, float x, float y, int64_t ts_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = ts_ns;
    ev.u.pointer.pointer_id = ptr_id;
    ev.u.pointer.pointer_type = ptype;
    ev.u.pointer.button = btn;
    ev.u.pointer.clicks = clicks;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    return ev;
}

static LnvEvent make_key_ev(LnvEventType type, LnvKey key, LnvKeyMods mods, int64_t ts_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = ts_ns;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    return ev;
}

/* ==== 1. Routing Order, Handled/HANDLED_TOO, Re-entrancy & Deferred PROPERTY_CHANGED ========= */

typedef struct RouteLog {
    char items[32][32];
    uint32_t count;
    LnvSubscription sub_to_cancel;
    LnvNode node_to_destroy;
    float prop_old_w;
    float prop_new_w;
    float bounds_w_during_prop;
    uint32_t prop_events;
} RouteLog;

static void log_push(RouteLog *log, const char *tag)
{
    if (log->count < 32u) {
        size_t len = strlen(tag);
        if (len >= 32u) len = 31u;
        memcpy(log->items[log->count], tag, len);
        log->items[log->count][len] = '\0';
        log->count++;
    }
}

static RouteLog *g_class_route_log = NULL;

static bool routing_widget_class_event(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    if (g_class_route_log != NULL && ev->type == LNV_UI_EVENT_CLICK) {
        log_push(g_class_route_log, ev->phase == LNV_PHASE_TARGET ? "cls:target" : "cls:bubble");
    }
    return false;
}

typedef struct NamedTag {
    RouteLog *log;
    const char *name;
    bool set_handled;
    bool cancel_sub;
    bool destroy_target;
} NamedTag;

static void routing_handler(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    NamedTag *nt = (NamedTag *)user;
    log_push(nt->log, nt->name);
    if (nt->set_handled) ev->handled = true;
    if (nt->cancel_sub && nt->log->sub_to_cancel.id != 0u) {
        lnv_ui_unsubscribe(ui, nt->log->sub_to_cancel);
        nt->log->sub_to_cancel.id = 0u;
    }
    if (nt->destroy_target && nt->log->node_to_destroy.id != 0u) {
        lnv_node_destroy(ui, nt->log->node_to_destroy);
        nt->log->node_to_destroy.id = 0u;
    }
}

static void prop_changed_handler(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    RouteLog *log = (RouteLog *)user;
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    LNV_CHECK_EQ_U64(ev->type, LNV_UI_EVENT_PROPERTY_CHANGED);
    LNV_CHECK_EQ_U64(ev->phase, LNV_PHASE_TARGET);
    LNV_REQUIRE(a != NULL);
    if (a->property == LNV_PROP_WIDTH) {
        log->prop_events++;
        log->prop_old_w = a->old_value.u.length.value;
        log->prop_new_w = a->new_value.u.length.value;
        log->bounds_w_during_prop = lnv_node_bounds(ui, ev->target).w;
    }
}

static void test_routing_handled_and_reentrancy(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId w_id = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root, parent, child;
    RouteLog log;
    NamedTag t_r_pre, t_p_pre, t_c_pre, t_c_1, t_c_2, t_p_bub, t_r_bub;
    LnvSubscription s_cancel = {0u};

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    static const LnvWidgetCallbacks route_cb = {
        (uint32_t)sizeof(LnvWidgetCallbacks), NULL, NULL, NULL, NULL, NULL, routing_widget_class_event, NULL, NULL, NULL,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "RouteBox";
    wd.base = "Control";
    wd.content = LNV_CONTENT_MULTIPLE;
    wd.callbacks = &route_cb;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &w_id) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, w_id, &parent) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, w_id, &child) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, parent) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, parent, child) == LNV_OK);

    /* 1. Full tunnel -> target (class cb before instance) -> bubble ordering + handled/HANDLED_TOO. */
    memset(&log, 0, sizeof(log));
    g_class_route_log = &log;

    t_r_pre = (NamedTag){&log, "root:pre", false, false, false};
    t_p_pre = (NamedTag){&log, "parent:pre", false, false, false};
    t_c_pre = (NamedTag){&log, "child:pre", false, false, false};
    t_c_1 = (NamedTag){&log, "child:1", true, false, false};   /* sets handled = true */
    t_c_2 = (NamedTag){&log, "child:2", false, false, false};  /* skipped because handled */
    t_p_bub = (NamedTag){&log, "parent:bub", false, false, false}; /* skipped */
    t_r_bub = (NamedTag){&log, "root:too", false, false, false};   /* HANDLED_TOO -> still runs! */

    LNV_CHECK_OK(lnv_node_on(ui, root, LNV_UI_EVENT_CLICK, LNV_HANDLER_PREVIEW, routing_handler, &t_r_pre, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, parent, LNV_UI_EVENT_CLICK, LNV_HANDLER_PREVIEW, routing_handler, &t_p_pre, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, child, LNV_UI_EVENT_CLICK, LNV_HANDLER_PREVIEW, routing_handler, &t_c_pre, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, child, LNV_UI_EVENT_CLICK, 0u, routing_handler, &t_c_1, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, child, LNV_UI_EVENT_CLICK, 0u, routing_handler, &t_c_2, &s_cancel));
    LNV_CHECK_OK(lnv_node_on(ui, parent, LNV_UI_EVENT_CLICK, 0u, routing_handler, &t_p_bub, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, root, LNV_UI_EVENT_CLICK, LNV_HANDLER_HANDLED_TOO, routing_handler, &t_r_bub, NULL));

    /* LNV_UI_EVENT_CLICK has BUBBLE routing -> runs target + bubble (no tunnel).
       Wait: test tunnel on POINTER_DOWN (TUNNEL_BUBBLE) and bubble on CLICK! */
    LNV_CHECK_OK(lnv_ui_dispatch(ui, child, LNV_UI_EVENT_CLICK, NULL));
    LNV_CHECK_EQ_U64(log.count, 3u);
    LNV_CHECK(strcmp(log.items[0], "cls:target") == 0);
    LNV_CHECK(strcmp(log.items[1], "child:1") == 0);
    LNV_CHECK(strcmp(log.items[2], "root:too") == 0);

    /* Now test TUNNEL_BUBBLE with POINTER_DOWN (class cb does not log POINTER_DOWN). */
    memset(&log, 0, sizeof(log));
    t_c_1.set_handled = false;
    t_c_1.cancel_sub = true;
    t_c_1.destroy_target = true;
    log.sub_to_cancel = s_cancel;
    log.node_to_destroy = child;

    LNV_CHECK_OK(lnv_node_on(ui, root, LNV_UI_EVENT_POINTER_DOWN, LNV_HANDLER_PREVIEW, routing_handler, &t_r_pre, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, parent, LNV_UI_EVENT_POINTER_DOWN, LNV_HANDLER_PREVIEW, routing_handler, &t_p_pre, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, child, LNV_UI_EVENT_POINTER_DOWN, LNV_HANDLER_PREVIEW, routing_handler, &t_c_pre, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, child, LNV_UI_EVENT_POINTER_DOWN, 0u, routing_handler, &t_c_1, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, child, LNV_UI_EVENT_POINTER_DOWN, 0u, routing_handler, &t_c_2, &log.sub_to_cancel));
    LNV_CHECK_OK(lnv_node_on(ui, parent, LNV_UI_EVENT_POINTER_DOWN, 0u, routing_handler, &t_p_bub, NULL));

    LNV_CHECK_OK(lnv_ui_dispatch(ui, child, LNV_UI_EVENT_POINTER_DOWN, NULL));
    /* child:1 unsubscribed child:2 and deferred-destroyed child; parent:bub still runs safely, child is gone after. */
    LNV_CHECK(!lnv_node_is_valid(ui, child));
    LNV_CHECK_EQ_U64(log.count, 5u);
    LNV_CHECK(strcmp(log.items[0], "root:pre") == 0);
    LNV_CHECK(strcmp(log.items[1], "parent:pre") == 0);
    LNV_CHECK(strcmp(log.items[2], "child:pre") == 0);
    LNV_CHECK(strcmp(log.items[3], "child:1") == 0);
    LNV_CHECK(strcmp(log.items[4], "parent:bub") == 0);

    g_class_route_log = NULL;

    /* 2. Deferred LNV_UI_EVENT_PROPERTY_CHANGED: coalesces writes and fires AFTER layout! */
    memset(&log, 0, sizeof(log));
    LNV_CHECK_OK(lnv_node_set_length(ui, parent, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, parent, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
    step_frame(ui, 800.0f, 600.0f, 10 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, parent).w, 100.0f, 1e-4f);

    LNV_CHECK_OK(lnv_node_on(ui, parent, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, prop_changed_handler, &log, NULL));
    LNV_CHECK_OK(lnv_node_set_length(ui, parent, LNV_PROP_WIDTH, lnv_length_dp(150.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, parent, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
    /* Must NOT have fired synchronously before lnv_ui_update! */
    LNV_CHECK_EQ_U64(log.prop_events, 0u);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));

    step_frame(ui, 800.0f, 600.0f, 20 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(log.prop_events, 1u);
    LNV_CHECK_NEAR(log.prop_old_w, 100.0f, 1e-4f);
    LNV_CHECK_NEAR(log.prop_new_w, 240.0f, 1e-4f);
    /* Subscriber saw the NEW layout bounds (240 dp) per RFC-0011 §7.1! */
    LNV_CHECK_NEAR(log.bounds_w_during_prop, 240.0f, 1e-4f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 2. Hit-Testing (zIndex, Transform, Clip, hitTestVisible, Custom) & Hover/Cursor ======== */

static bool circle_hit_test(const LnvWidgetSelf *self, LnvVec2 local_pt)
{
    LnvRect b = lnv_node_bounds(self->ui, self->node);
    float cx = b.w * 0.5f;
    float cy = b.h * 0.5f;
    float r = (b.w < b.h ? b.w : b.h) * 0.5f;
    float dx = local_pt.x - cx;
    float dy = local_pt.y - cy;
    return (dx * dx + dy * dy) <= r * r;
}

typedef struct HoverLog {
    uint32_t enters;
    uint32_t leaves;
    LnvVec2 last_local;
} HoverLog;

static void hover_enter_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    HoverLog *hl = (HoverLog *)user;
    LNV_UNUSED(ui);
    hl->enters++;
    hl->last_local = ev->position;
}

static void hover_leave_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    HoverLog *hl = (HoverLog *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    hl->leaves++;
}

static void test_hit_test_zindex_transform_clip_hover_cursor(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices host;
    EvHostRecorder hrec;
    LnvWidgetClassId circle_id = 0u, box_id = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root, abs_p, a, b, clip_p, clip_child, xform_n, circ;
    HoverLog hlog;
    LnvEvent ev;

    memset(&hrec, 0, sizeof(hrec));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.set_cursor = host_set_cursor;
    host.set_text_input = host_set_text_input;
    host.user = &hrec;
    ud.host = &host;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "EvBox";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &box_id) == LNV_OK);

    static const LnvWidgetCallbacks circle_cb = {
        (uint32_t)sizeof(LnvWidgetCallbacks), NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, circle_hit_test,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "CircleHit";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    wd.callbacks = &circle_cb;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &circle_id) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &abs_p) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, abs_p) == LNV_OK);

    /* Overlapping siblings A (zIndex=5) and B (zIndex=0, later in doc order): A wins! */
    LNV_REQUIRE(lnv_node_create(ui, box_id, &a) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, box_id, &b) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, abs_p, a) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, abs_p, b) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, a, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, a, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_int(ui, a, LNV_PROP_Z_INDEX, 5));
    LNV_CHECK_OK(lnv_node_set_enum(ui, a, LNV_PROP_CURSOR, LNV_CURSOR_POINTER));

    LNV_CHECK_OK(lnv_node_set_length(ui, b, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, b, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));

    /* Clipped parent at (200, 0, 50x50) with child at (0, 0, 120x50) -> x=280 clipped out. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &clip_p) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, box_id, &clip_child) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, abs_p, clip_p) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, clip_p, clip_child) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, clip_p, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, clip_p, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, clip_p, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(ui, clip_p, LNV_PROP_CLIP, true));
    LNV_CHECK_OK(lnv_node_set_length(ui, clip_child, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, clip_child, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));

    /* Transformed node at (0, 200, 100x50) shifted by +40x and scaled 2x around center (50,25). */
    LNV_REQUIRE(lnv_node_create(ui, box_id, &xform_n) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, abs_p, xform_n) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, xform_n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, xform_n, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, xform_n, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
    {
        LnvValue tv;
        memset(&tv, 0, sizeof(tv));
        tv.type = LNV_VALUE_TRANSFORM;
        tv.u.transform = lnv_mat3_mul(lnv_mat3_translate(40.0f, 0.0f), lnv_mat3_scale(2.0f, 1.0f));
        LNV_CHECK_OK(lnv_node_set(ui, xform_n, LNV_PROP_TRANSFORM, &tv));
    }

    /* Custom circular hit_test node at (400, 0, 100x100) -> center (450, 50) hits, corner (405, 5) misses. */
    LNV_REQUIRE(lnv_node_create(ui, circle_id, &circ) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, abs_p, circ) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, circ, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(400.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, circ, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, circ, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));

    step_frame(ui, 800.0f, 600.0f, 10 * LNV_NS_PER_MS);

    /* zIndex test */
    LNV_CHECK(lnv_node_eq(lnv_ui_hit_test(ui, lnv_vec2(50.0f, 50.0f)), a));
    /* hitTestVisible=false lets B win */
    LNV_CHECK_OK(lnv_node_set_bool(ui, a, LNV_PROP_HIT_TEST_VISIBLE, false));
    LNV_CHECK(lnv_node_eq(lnv_ui_hit_test(ui, lnv_vec2(50.0f, 50.0f)), b));
    LNV_CHECK_OK(lnv_node_set_bool(ui, a, LNV_PROP_HIT_TEST_VISIBLE, true));
    LNV_CHECK(lnv_node_eq(lnv_ui_hit_test(ui, lnv_vec2(50.0f, 50.0f)), a));

    /* Clip test */
    LNV_CHECK(lnv_node_eq(lnv_ui_hit_test(ui, lnv_vec2(225.0f, 25.0f)), clip_child));
    LNV_CHECK(!lnv_node_eq(lnv_ui_hit_test(ui, lnv_vec2(280.0f, 25.0f)), clip_child));

    /* Transform test: origin=(50,25), scale 2x in X + translate +40 => visual X spans [50-100+40, 50+100+40] = [-10, 190]. */
    LNV_CHECK(lnv_node_eq(lnv_ui_hit_test(ui, lnv_vec2(170.0f, 225.0f)), xform_n));
    LNV_CHECK(!lnv_node_eq(lnv_ui_hit_test(ui, lnv_vec2(210.0f, 225.0f)), xform_n));

    /* Custom circular hit_test */
    LNV_CHECK(lnv_node_eq(lnv_ui_hit_test(ui, lnv_vec2(450.0f, 50.0f)), circ));
    LNV_CHECK(!lnv_node_eq(lnv_ui_hit_test(ui, lnv_vec2(405.0f, 5.0f)), circ));

    /* Hover + cursor host sync + WINDOW_POINTER_LEAVE */
    memset(&hlog, 0, sizeof(hlog));
    LNV_CHECK_OK(lnv_node_on(ui, a, LNV_UI_EVENT_POINTER_ENTER, 0u, hover_enter_cb, &hlog, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, a, LNV_UI_EVENT_POINTER_LEAVE, 0u, hover_leave_cb, &hlog, NULL));

    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 30.0f, 40.0f, 20 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 20 * LNV_NS_PER_MS);

    LNV_CHECK_EQ_U64(hlog.enters, 1u);
    LNV_CHECK_EQ_U64(hlog.leaves, 0u);
    LNV_CHECK_NEAR(hlog.last_local.x, 30.0f, 1e-4f);
    LNV_CHECK_NEAR(hlog.last_local.y, 40.0f, 1e-4f);
    LNV_CHECK((lnv_node_states(ui, a) & LNV_STATE_HOVER) != 0u);
    LNV_CHECK(hrec.cursor_calls >= 1u);
    LNV_CHECK_EQ_U64(hrec.last_cursor, LNV_CURSOR_POINTER);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_POINTER_LEAVE;
    ev.timestamp_ns = 30 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 30 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(hlog.leaves, 1u);
    LNV_CHECK((lnv_node_states(ui, a) & LNV_STATE_HOVER) == 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 3. Pointer Capture, Gestures (Click/DoubleClick/Drag/LongPress) & Wheel Scroll ========= */

typedef struct GestureLog {
    uint32_t clicks;
    uint32_t double_clicks;
    uint32_t long_presses;
    uint32_t drag_starts;
    uint32_t drag_moves;
    uint32_t drag_ends;
    uint32_t scrolls;
    LnvVec2 last_drag_delta;
    LnvVec2 last_scroll_offset;
    LnvVec2 last_scroll_delta;
} GestureLog;

static void gesture_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    GestureLog *g = (GestureLog *)user;
    LNV_UNUSED(ui);
    if (ev->type == LNV_UI_EVENT_CLICK) g->clicks++;
    else if (ev->type == LNV_UI_EVENT_DOUBLE_CLICK) g->double_clicks++;
    else if (ev->type == LNV_UI_EVENT_LONG_PRESS) g->long_presses++;
    else if (ev->type == LNV_UI_EVENT_DRAG_START) {
        g->drag_starts++;
        g->last_drag_delta = ((const LnvDragEventArgs *)ev->args)->delta;
    } else if (ev->type == LNV_UI_EVENT_DRAG_MOVE) {
        g->drag_moves++;
        g->last_drag_delta = ((const LnvDragEventArgs *)ev->args)->delta;
    } else if (ev->type == LNV_UI_EVENT_DRAG_END) {
        g->drag_ends++;
        g->last_drag_delta = ((const LnvDragEventArgs *)ev->args)->delta;
    } else if (ev->type == LNV_UI_EVENT_SCROLL) {
        const LnvScrollEventArgs *sa = (const LnvScrollEventArgs *)ev->args;
        g->scrolls++;
        g->last_scroll_offset = sa->offset;
        g->last_scroll_delta = sa->delta;
    }
}

static void test_capture_gestures_and_wheel_scroll(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId box_id = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root, sv, content, btn;
    GestureLog g;
    LnvEvent ev;
    int64_t deadline = INT64_MAX;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(ui), true); /* the wheel moves at once */

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "GestureBox";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &box_id) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &content) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, box_id, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, sv, content) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, content, btn) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(600.0f)));

    memset(&g, 0, sizeof(g));
    LNV_CHECK_OK(lnv_node_on(ui, root, LNV_UI_EVENT_CLICK, 0u, gesture_cb, &g, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, root, LNV_UI_EVENT_DOUBLE_CLICK, 0u, gesture_cb, &g, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, root, LNV_UI_EVENT_LONG_PRESS, 0u, gesture_cb, &g, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, root, LNV_UI_EVENT_DRAG_START, 0u, gesture_cb, &g, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, root, LNV_UI_EVENT_DRAG_MOVE, 0u, gesture_cb, &g, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, root, LNV_UI_EVENT_DRAG_END, 0u, gesture_cb, &g, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, root, LNV_UI_EVENT_SCROLL, 0u, gesture_cb, &g, NULL));

    step_frame(ui, 800.0f, 600.0f, 100 * LNV_NS_PER_MS);

    /* 1. Single & double click (move 2 dp < 4 dp mouse threshold still clicks). */
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 2u, 50.0f, 50.0f, 110 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 0u, 52.0f, 50.0f, 115 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev = make_ptr_ev(LNV_EVENT_POINTER_UP, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 2u, 52.0f, 50.0f, 120 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 120 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(g.clicks, 1u);
    LNV_CHECK_EQ_U64(g.double_clicks, 1u);
    LNV_CHECK_EQ_U64(g.drag_starts, 0u);

    /* 2. Mouse drag (> 4 dp threshold) starts drag and suppresses click on release. */
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, 50.0f, 50.0f, 200 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 0u, 60.0f, 50.0f, 210 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 0u, 75.0f, 60.0f, 220 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev = make_ptr_ev(LNV_EVENT_POINTER_UP, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, 75.0f, 60.0f, 230 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 230 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(g.clicks, 1u); /* unchanged */
    LNV_CHECK_EQ_U64(g.drag_starts, 1u);
    LNV_CHECK_EQ_U64(g.drag_moves, 1u);
    LNV_CHECK_EQ_U64(g.drag_ends, 1u);
    LNV_CHECK_NEAR(g.last_drag_delta.x, 25.0f, 1e-4f);
    LNV_CHECK_NEAR(g.last_drag_delta.y, 10.0f, 1e-4f);

    /* 3. Touch 500 ms long-press deadline + firing + click suppression. */
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 7u, LNV_POINTER_TOUCH, LNV_BUTTON_LEFT, 1u, 50.0f, 50.0f, 1000 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 1000 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(g.long_presses, 0u);
    /* Touch move 6 dp (< 8 dp touch drag threshold) must NOT start drag or cancel long-press! */
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 7u, LNV_POINTER_TOUCH, LNV_BUTTON_LEFT, 0u, 56.0f, 50.0f, 1100 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 1100 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(g.drag_starts, 1u);
    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
    LNV_CHECK_EQ_INT(deadline, 1500 * LNV_NS_PER_MS);

    step_frame(ui, 800.0f, 600.0f, 1500 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(g.long_presses, 1u);
    ev = make_ptr_ev(LNV_EVENT_POINTER_UP, 7u, LNV_POINTER_TOUCH, LNV_BUTTON_LEFT, 1u, 56.0f, 50.0f, 1550 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 1550 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(g.clicks, 1u); /* still 1, suppressed by long-press */

    /* 4. Wheel scrolling on ScrollView bubbles LNV_UI_EVENT_SCROLL to root. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = 1600 * LNV_NS_PER_MS;
    ev.u.pointer.x = 50.0f;
    ev.u.pointer.y = 50.0f;
    ev.u.pointer.wheel_y = -1.0f; /* scroll down -> +48 dp */
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 1600 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(g.scrolls, 1u);
    LNV_CHECK_NEAR(g.last_scroll_offset.y, 48.0f, 1e-4f);
    LNV_CHECK_NEAR(g.last_scroll_delta.y, 48.0f, 1e-4f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static LnvVec2 wheel_scroll_(LnvUi *ui, LnvNode sv, float dip_x, float dip_y, LnvWheelFlags flags, LnvKeyMods mods)
{
    static int64_t t_ns = 1000 * LNV_NS_PER_MS;
    LnvValue v;
    LnvEvent ev;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    LNV_CHECK_OK(lnv_node_set(ui, sv, LNV_PROP_SCROLL_OFFSET, &v));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = (t_ns += 16 * LNV_NS_PER_MS);
    ev.u.pointer.x = 50.0f;
    ev.u.pointer.y = 50.0f;
    ev.u.pointer.wheel_x = dip_x / 20.0f;
    ev.u.pointer.wheel_y = dip_y / 20.0f;
    ev.u.pointer.wheel_unit_dip = 20.0f;
    ev.u.pointer.wheel_flags = flags;
    ev.u.pointer.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, t_ns);
    LNV_CHECK_OK(lnv_node_get(ui, sv, LNV_PROP_SCROLL_OFFSET, &v));
    return v.u.vec2;
}

/* The content moves as far as the event says: that has the system's settings in it. */
static void test_wheel_distance(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode sv, content;
    LnvValue scroll_x = lnv_value_enum(1u);
    LnvVec2 at;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(ui), true); /* the wheel moves at once */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &content) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, sv, content) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set(ui, sv, LNV_PROP_SCROLL_X, &scroll_x));
    LNV_CHECK_OK(lnv_node_set_length(ui, content, LNV_PROP_WIDTH, lnv_length_dp(3000.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, content, LNV_PROP_HEIGHT, lnv_length_dp(3000.0f)));
    step_frame(ui, 800.0f, 600.0f, 16 * LNV_NS_PER_MS);

    at = wheel_scroll_(ui, sv, 0.0f, -30.0f, 0u, 0u);
    LNV_CHECK_NEAR(at.y, 30.0f, 1e-3f);
    at = wheel_scroll_(ui, sv, 25.0f, 0.0f, 0u, 0u);
    LNV_CHECK_NEAR(at.x, 25.0f, 1e-3f);
    /* A page for each notch: the event has the window's height, the view moves by less than its own. */
    at = wheel_scroll_(ui, sv, 0.0f, -600.0f, 0u, 0u);
    LNV_CHECK_NEAR(at.y, 180.0f, 1e-3f);
    /* Fingers on a touchpad are followed however far they go. */
    at = wheel_scroll_(ui, sv, 0.0f, -600.0f, LNV_WHEEL_PRECISE, 0u);
    LNV_CHECK_NEAR(at.y, 600.0f, 1e-3f);
    at = wheel_scroll_(ui, sv, 0.0f, -40.0f, 0u, LNV_MOD_SHIFT);
    LNV_CHECK_NEAR(at.x, 40.0f, 1e-3f);
    LNV_CHECK_NEAR(at.y, 0.0f, 1e-3f);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* ==== 4. Focus (Tab Order, Scope, Arrow Nav, Fallback), IME Caret & Widget Timers ============ */

typedef struct FocusWidgetState {
    uint32_t timer_fires;
    char last_text[32];
    char last_editing[32];
} FocusWidgetState;

static bool focus_widget_event(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    FocusWidgetState *st = (FocusWidgetState *)self->state;
    if (ev->type == LNV_UI_EVENT_FOCUS_GAINED) {
        lnv_widget_set_text_input(self, true, lnv_rect(10.0f, 4.0f, 2.0f, 20.0f));
        lnv_widget_request_timer(self, 500 * LNV_NS_PER_MS);
    } else if (ev->type == LNV_UI_EVENT_FOCUS_LOST) {
        lnv_widget_set_text_input(self, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    } else if (ev->type == LNV_UI_EVENT_TIMER) {
        st->timer_fires++;
    } else if (ev->type == LNV_UI_EVENT_TEXT_INPUT && ev->input != NULL && ev->input->u.text.text != NULL) {
        size_t len = strlen(ev->input->u.text.text);
        if (len >= sizeof(st->last_text)) len = sizeof(st->last_text) - 1u;
        memcpy(st->last_text, ev->input->u.text.text, len);
        st->last_text[len] = '\0';
    } else if (ev->type == LNV_UI_EVENT_TEXT_EDITING && ev->input != NULL && ev->input->u.editing.text != NULL) {
        size_t len = strlen(ev->input->u.editing.text);
        if (len >= sizeof(st->last_editing)) len = sizeof(st->last_editing) - 1u;
        memcpy(st->last_editing, ev->input->u.editing.text, len);
        st->last_editing[len] = '\0';
    }
    return false;
}

static uint32_t g_timer_check_count = 0u;

static void timer_obs_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    (*(uint32_t *)user)++;
}

static void test_focus_tab_scope_arrow_ime_and_timers(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices host;
    EvHostRecorder hrec;
    LnvWidgetClassId inp_id = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root, abs_p, outer, scope, b0, b1, b2, b_neg;
    LnvEvent ev;
    int64_t deadline = INT64_MAX;
    uint32_t timer_hits = 0u;
    char text_buf[32];

    memset(&hrec, 0, sizeof(hrec));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.set_cursor = host_set_cursor;
    host.set_text_input = host_set_text_input;
    host.user = &hrec;
    ud.host = &host;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);

    static const LnvWidgetCallbacks focus_cb = {
        (uint32_t)sizeof(LnvWidgetCallbacks), NULL, NULL, NULL, NULL, NULL, focus_widget_event, NULL, NULL, NULL,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "FocusInput";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    wd.focusable = true;
    wd.state_size = sizeof(FocusWidgetState);
    wd.state_align = LNV_ALIGNOF(FocusWidgetState);
    wd.callbacks = &focus_cb;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &inp_id) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &abs_p) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, inp_id, &outer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &scope) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, inp_id, &b0) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, inp_id, &b1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, inp_id, &b2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, inp_id, &b_neg) == LNV_OK);

    LNV_REQUIRE(lnv_node_append(ui, root, abs_p) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, abs_p, outer) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, abs_p, scope) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, scope, b0) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, scope, b1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, scope, b2) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, scope, b_neg) == LNV_OK);

    /* Position scope at (100, 50), and place b0/b1/b2 in a 2x2 grid inside scope! */
    LNV_CHECK_OK(lnv_node_set_bool(ui, scope, LNV_PROP_FOCUS_SCOPE, true));
    LNV_CHECK_OK(lnv_node_set_length(ui, scope, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, scope, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, scope, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, scope, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));

    /* b0: tabIndex=0 at (0,0); b1: tabIndex=2 at (120,0); b2: tabIndex=1 at (0,80); b_neg: tabIndex=-1 */
    LNV_CHECK_OK(lnv_node_set_length(ui, b0, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, b0, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));

    LNV_CHECK_OK(lnv_node_set_int(ui, b1, LNV_PROP_TAB_INDEX, 2));
    LNV_CHECK_OK(lnv_node_set_length(ui, b1, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, b1, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, b1, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));

    LNV_CHECK_OK(lnv_node_set_int(ui, b2, LNV_PROP_TAB_INDEX, 1));
    LNV_CHECK_OK(lnv_node_set_length(ui, b2, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, b2, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, b2, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));

    LNV_CHECK_OK(lnv_node_set_int(ui, b_neg, LNV_PROP_TAB_INDEX, -1));
    LNV_CHECK_OK(lnv_node_set_length(ui, b_neg, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, b_neg, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, b_neg, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, b_neg, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));

    LNV_CHECK_OK(lnv_node_on(ui, b0, LNV_UI_EVENT_TIMER, 0u, timer_obs_cb, &timer_hits, NULL));
    step_frame(ui, 800.0f, 600.0f, 100 * LNV_NS_PER_MS);

    /* Focus b0 via pointer -> FOCUS_VISIBLE is OFF, IME caret = (100+10, 50+4), timer at 500ms requested! */
    LNV_CHECK_OK(lnv_node_focus(ui, b0, LNV_FOCUS_POINTER));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), b0));
    LNV_CHECK((lnv_node_states(ui, b0) & LNV_STATE_FOCUSED) != 0u);
    LNV_CHECK((lnv_node_states(ui, b0) & LNV_STATE_FOCUS_VISIBLE) == 0u);
    LNV_CHECK(hrec.last_text_input_enabled);
    LNV_CHECK_NEAR(hrec.last_caret.x, 110.0f, 1e-4f);
    LNV_CHECK_NEAR(hrec.last_caret.y, 54.0f, 1e-4f);

    /* Verify widget timer deadline surfaced in lnv_ui_needs_frame and fires at t=500ms! */
    step_frame(ui, 800.0f, 600.0f, 200 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
    LNV_CHECK_EQ_INT(deadline, 500 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(timer_hits, 0u);
    step_frame(ui, 800.0f, 600.0f, 500 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(timer_hits, 1u);

    /* Text input string copy: caller mutates buffer immediately after push_event, UI still sees original! */
    memcpy(text_buf, "hello-ui", 9u);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = 510 * LNV_NS_PER_MS;
    ev.u.text.text = text_buf;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    memcpy(text_buf, "XXXXXXXX", 9u);
    step_frame(ui, 800.0f, 600.0f, 510 * LNV_NS_PER_MS);

    /* Tab inside focusScope: order MUST be b2(1) -> b1(2) -> b0(0) -> wrap to b2(1)! Never leaves scope to outer, never visits b_neg(-1)! */
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), b2));
    LNV_CHECK((lnv_node_states(ui, b2) & LNV_STATE_FOCUS_VISIBLE) != 0u);

    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), b1));

    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), b0));

    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_PREV));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), b1));

    /* Directional arrow navigation: from b0(0,0) RIGHT -> b1(120,0), from b0(0,0) DOWN -> b2(0,80). */
    LNV_CHECK_OK(lnv_node_focus(ui, b0, LNV_FOCUS_PROGRAM));
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_RIGHT));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), b1));
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_LEFT));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), b0));
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_DOWN));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), b2));
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_UP));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), b0));

    /* Negative tabIndex is programmatically focusable. */
    LNV_CHECK_OK(lnv_node_focus(ui, b_neg, LNV_FOCUS_PROGRAM));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), b_neg));

    /* Disabling focused node moves focus out during reconcile (RFC-0011 §7.3). */
    LNV_CHECK_OK(lnv_node_set_bool(ui, b_neg, LNV_PROP_ENABLED, false));
    step_frame(ui, 800.0f, 600.0f, 520 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, 0u);
    LNV_CHECK(!hrec.last_text_input_enabled);

    /* Detaching focused node clears/falls back focus immediately. */
    LNV_CHECK_OK(lnv_node_focus(ui, b0, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_node_detach(ui, b0));
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, 0u);
    LNV_UNUSED(g_timer_check_count);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 5. Commands, Shortcuts, Queue Overflow Retention & Zero Steady-State Allocs ============ */

typedef struct CmdCounter {
    uint32_t global_hits;
    uint32_t scoped_hits;
} CmdCounter;

static void cmd_global_exec(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    ((CmdCounter *)user)->global_hits++;
}

static void cmd_scoped_exec(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    ((CmdCounter *)user)->scoped_hits++;
}

/* Gemini review [10#9]: a TIMER handler that asks again for a deadline that has already passed must wait for the
   next frame, not run again in the same frame. The handler stops re-requesting after 1000 runs so that a regression
   fails instead of hanging. */
typedef struct TickerState {
    uint32_t fires;
} TickerState;

static LnvResult ticker_init(const LnvWidgetSelf *self)
{
    lnv_widget_request_timer(self, 0);
    return LNV_OK;
}

static bool ticker_event(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    TickerState *st = (TickerState *)self->state;
    if (ev->type == LNV_UI_EVENT_TIMER) {
        st->fires++;
        if (st->fires < 1000u) lnv_widget_request_timer(self, 0);
    }
    return false;
}

static uint32_t g_ticker_fires;

static void ticker_obs_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    LNV_UNUSED(user);
    g_ticker_fires++;
}

static void test_timer_rerequested_when_due_waits_for_next_frame(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId cls = 0u;
    LnvWidgetClassDesc wd;
    LnvNode node = {0u};
    int64_t deadline = INT64_MAX;
    static const LnvWidgetCallbacks ticker_cb = {
        (uint32_t)sizeof(LnvWidgetCallbacks), ticker_init, NULL, NULL, NULL, NULL, ticker_event, NULL, NULL, NULL,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "Ticker";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    wd.state_size = sizeof(TickerState);
    wd.state_align = LNV_ALIGNOF(TickerState);
    wd.callbacks = &ticker_cb;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &cls) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, cls, &node) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), node) == LNV_OK);
    g_ticker_fires = 0u;
    LNV_CHECK_OK(lnv_node_on(ui, node, LNV_UI_EVENT_TIMER, 0u, ticker_obs_cb, NULL, NULL));

    step_frame(ui, 200.0f, 100.0f, 100 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(g_ticker_fires, 1u);
    /* The new request is still pending and already due. */
    LNV_CHECK(lnv_ui_needs_frame(ui, &deadline));
    step_frame(ui, 200.0f, 100.0f, 116 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(g_ticker_fires, 2u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_commands_shortcuts_queue_overflow_and_zero_alloc(void)
{
    EvCountAlloc cas;
    LnvAllocator ca;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId btn_id = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root, panel, btn1, btn2;
    LnvCommand cmd_global = {0u}, cmd_scoped = {0u};
    LnvCommandDesc cmdd;
    CmdCounter cc;
    LnvEvent ev;
    uint32_t i;

    memset(&cas, 0, sizeof(cas));
    memset(&ca, 0, sizeof(ca));
    ca = lnv_allocator_init();
    ca.alloc = ev_alloc;
    ca.realloc = ev_realloc;
    ca.free = ev_free;
    ca.user = &cas;

    cd.allocator = &ca;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);

    {
        LnvPropertyDesc cmd_prop;
        memset(&cmd_prop, 0, sizeof(cmd_prop));
        cmd_prop.name = "command";
        cmd_prop.type = LNV_VALUE_COMMAND;
        cmd_prop.default_value.type = LNV_VALUE_COMMAND;
        cmd_prop.flags = LNV_PROP_AFFECTS_RENDER;
        memset(&wd, 0, sizeof(wd));
        wd.size = (uint32_t)sizeof(wd);
        wd.name = "CmdButton";
        wd.base = "Control";
        wd.content = LNV_CONTENT_NONE;
        wd.focusable = true;
        wd.properties = &cmd_prop;
        wd.property_count = 1u;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &btn_id) == LNV_OK);
    }

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &panel) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_id, &btn1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_id, &btn2) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, panel) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, panel, btn1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, btn2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, btn1, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn1, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn2, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn2, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));

    /* Create global and panel-scoped commands sharing the same Primary+S shortcut. */
    memset(&cc, 0, sizeof(cc));
    cmdd = lnv_command_desc_default();
    cmdd.name = "file.save";
    cmdd.label = "Save";
    cmdd.shortcut.key = (LnvKey)'s';
    cmdd.shortcut.mods = LNV_MOD_PRIMARY;
    cmdd.execute = cmd_global_exec;
    cmdd.user = &cc;
    LNV_REQUIRE(lnv_ui_command_create(ui, &cmdd, &cmd_global) == LNV_OK);
    /* Duplicate name in same scope rejected. */
    LNV_CHECK_EQ_INT(lnv_ui_command_create(ui, &cmdd, &cmd_scoped), LNV_ERR_ALREADY_EXISTS);

    cmdd.scope = panel;
    cmdd.execute = cmd_scoped_exec;
    LNV_REQUIRE(lnv_ui_command_create(ui, &cmdd, &cmd_scoped) == LNV_OK);

    /* Bind btn1 to cmd_scoped via LNV_PROP_COMMAND. */
    {
        LnvValue cv;
        memset(&cv, 0, sizeof(cv));
        cv.type = LNV_VALUE_COMMAND;
        cv.u.command = cmd_scoped;
        LNV_CHECK_OK(lnv_node_set(ui, btn1, LNV_PROP_COMMAND, &cv));
    }

    step_frame(ui, 800.0f, 600.0f, 10 * LNV_NS_PER_MS);

    /* Focus inside panel -> Primary+S runs scoped command! */
    LNV_CHECK_OK(lnv_node_focus(ui, btn1, LNV_FOCUS_PROGRAM));
    ev = make_key_ev(LNV_EVENT_KEY_DOWN, (LnvKey)'s', LNV_MOD_PRIMARY, 20 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 20 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(cc.scoped_hits, 1u);
    LNV_CHECK_EQ_U64(cc.global_hits, 0u);

    /* Focus outside panel (btn2) -> Primary+S runs global command! */
    LNV_CHECK_OK(lnv_node_focus(ui, btn2, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 30 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(cc.scoped_hits, 1u);
    LNV_CHECK_EQ_U64(cc.global_hits, 1u);

    /* Disabling cmd_scoped sets LNV_STATE_DISABLED on bound btn1 & rejects execute with PRECONDITION! */
    lnv_ui_command_set_enabled(ui, cmd_scoped, false);
    LNV_CHECK(!lnv_ui_command_is_enabled(ui, cmd_scoped));
    LNV_CHECK_EQ_INT(lnv_ui_command_execute(ui, cmd_scoped), LNV_ERR_PRECONDITION);
    step_frame(ui, 800.0f, 600.0f, 40 * LNV_NS_PER_MS);
    LNV_CHECK((lnv_node_states(ui, btn1) & LNV_STATE_DISABLED) != 0u);

    lnv_ui_command_set_enabled(ui, cmd_scoped, true);
    step_frame(ui, 800.0f, 600.0f, 50 * LNV_NS_PER_MS);
    LNV_CHECK((lnv_node_states(ui, btn1) & LNV_STATE_DISABLED) == 0u);

    /* Shortcut display formatting (size query, small buffer, platform PRIMARY). */
    {
        LnvShortcut sc;
        char buf[32];
        size_t len = 0u;
        sc.key = (LnvKey)'s';
        sc.mods = LNV_MOD_PRIMARY | LNV_MOD_SHIFT;
        LNV_CHECK_OK(lnv_ui_shortcut_text(ui, sc, NULL, 0u, &len));
        LNV_CHECK(len > 0u);
        LNV_CHECK_EQ_INT(lnv_ui_shortcut_text(ui, sc, buf, 3u, &len), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_OK(lnv_ui_shortcut_text(ui, sc, buf, sizeof(buf), &len));
#if defined(__APPLE__)
        LNV_CHECK(strcmp(buf, "Shift+Cmd+S") == 0);
#else
        LNV_CHECK(strcmp(buf, "Ctrl+Shift+S") == 0);
#endif
    }

    /* Queue overflow at LNV_UI_MAX_QUEUED_EVENTS (4096): regular moves dropped, POINTER_UP retained! */
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 9u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, 20.0f, 20.0f, 60 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    for (i = 1u; i < LNV_UI_MAX_QUEUED_EVENTS; ++i) {
        ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 9u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 0u, 20.0f, 20.0f,
                         (60 + (int64_t)i) * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    }
    /* Next regular move overflows with LNV_ERR_LIMIT_EXCEEDED. */
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 9u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 0u, 20.0f, 20.0f, 5000 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT(lnv_ui_push_event(ui, &ev), LNV_ERR_LIMIT_EXCEEDED);
    /* Critical POINTER_UP is still accepted! */
    ev = make_ptr_ev(LNV_EVENT_POINTER_UP, 9u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, 20.0f, 20.0f, 5001 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 5001 * LNV_NS_PER_MS);
    /* Released cleanly -> LNV_STATE_PRESSED cleared! */
    LNV_CHECK((lnv_node_states(ui, btn1) & LNV_STATE_PRESSED) == 0u);

    /* Steady-state zero-alloc check across hover + press + release + Tab focus cycles (RFC-0011 §14). */
    /* Warm up both hovered/pressed/focused style sets and scratch buffers. */
    for (i = 0u; i < 2u; ++i) {
        int64_t t = (6000 + (int64_t)i * 100) * LNV_NS_PER_MS;
        ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 20.0f, 20.0f, t);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, 20.0f, 20.0f, t + 10);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev = make_ptr_ev(LNV_EVENT_POINTER_UP, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, 20.0f, 20.0f, t + 20);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev = make_key_ev(LNV_EVENT_KEY_DOWN, LNV_KEY_TAB, 0u, t + 30);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        step_frame(ui, 800.0f, 600.0f, t + 40);
    }

    {
        uint64_t a0 = cas.allocs;
        uint64_t r0 = cas.reallocs;
        for (i = 0u; i < 20u; ++i) {
            int64_t t = (7000 + (int64_t)i * 100) * LNV_NS_PER_MS;
            ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 20.0f, 20.0f, t);
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, 20.0f, 20.0f, t + 10);
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            ev = make_ptr_ev(LNV_EVENT_POINTER_UP, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, 20.0f, 20.0f, t + 20);
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            ev = make_key_ev(LNV_EVENT_KEY_DOWN, LNV_KEY_TAB, 0u, t + 30);
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            step_frame(ui, 800.0f, 600.0f, t + 40);
        }
        LNV_CHECK_EQ_U64(cas.allocs - a0, 0u);
        LNV_CHECK_EQ_U64(cas.reallocs - r0, 0u);
    }

    lnv_ui_command_destroy(ui, cmd_scoped);
    lnv_ui_command_destroy(ui, cmd_global);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(cas.live_bytes, 0u);
}

/* ==== 6. Hover & Pressed Ancestor Chains, Multi-Pointer, Detach & Zero-Alloc (RFC-0011 §7.2) = */

typedef struct ChainEvLog {
    char items[32][24];
    uint32_t count;
} ChainEvLog;

typedef struct ChainTag {
    ChainEvLog *log;
    const char *label;
} ChainTag;

static void chain_ev_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    ChainTag *t = (ChainTag *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (t->log->count < 32u) {
        size_t len = strlen(t->label);
        if (len >= 24u) len = 23u;
        memcpy(t->log->items[t->log->count], t->label, len);
        t->log->items[t->log->count][len] = '\0';
        t->log->count++;
    }
}

static void test_hover_pressed_chains_and_detach(void)
{
    EvCountAlloc cas;
    LnvAllocator ca;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId btn_cls = 0u, txt_cls = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root, row, btn, txt, sib1, sib2;
    ChainEvLog log;
    ChainTag t_btn_enter, t_btn_leave, t_txt_enter, t_txt_leave;
    LnvEvent ev;
    uint32_t i;

    memset(&cas, 0, sizeof(cas));
    memset(&ca, 0, sizeof(ca));
    ca = lnv_allocator_init();
    ca.alloc = ev_alloc;
    ca.realloc = ev_realloc;
    ca.free = ev_free;
    ca.user = &cas;
    cd.allocator = &ca;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "ChainButton";
    wd.base = "Control";
    wd.content = LNV_CONTENT_SINGLE;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &btn_cls) == LNV_OK);

    wd.name = "ChainText";
    wd.content = LNV_CONTENT_NONE;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &txt_cls) == LNV_OK);

    /* Root -> Row(200x100) -> [btn(100x100, padding 20) -> txt(60x60), sib1(50x50), sib2(50x50)] */
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_cls, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, txt_cls, &txt) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, txt_cls, &sib1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, txt_cls, &sib2) == LNV_OK);

    LNV_REQUIRE(lnv_node_append(ui, root, row) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, row, btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, btn, txt) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, row, sib1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, row, sib2) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    {
        LnvValue pv;
        memset(&pv, 0, sizeof(pv));
        pv.type = LNV_VALUE_THICKNESS;
        pv.u.thickness = lnv_thickness_all(20.0f);
        LNV_CHECK_OK(lnv_node_set(ui, btn, LNV_PROP_PADDING, &pv));
    }
    LNV_CHECK_OK(lnv_node_set_length(ui, txt, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, txt, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sib1, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sib1, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sib2, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sib2, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));

    memset(&log, 0, sizeof(log));
    t_btn_enter = (ChainTag){&log, "btn:enter"};
    t_btn_leave = (ChainTag){&log, "btn:leave"};
    t_txt_enter = (ChainTag){&log, "txt:enter"};
    t_txt_leave = (ChainTag){&log, "txt:leave"};
    LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_POINTER_ENTER, 0u, chain_ev_cb, &t_btn_enter, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_POINTER_LEAVE, 0u, chain_ev_cb, &t_btn_leave, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, txt, LNV_UI_EVENT_POINTER_ENTER, 0u, chain_ev_cb, &t_txt_enter, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, txt, LNV_UI_EVENT_POINTER_LEAVE, 0u, chain_ev_cb, &t_txt_leave, NULL));

    step_frame(ui, 800.0f, 600.0f, 10 * LNV_NS_PER_MS);

    /* 1. Hover on Text (50, 50): BOTH Button and Text have HOVER; ENTER fires shallow->deep (btn then txt). */
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 50.0f, 50.0f, 20 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 20 * LNV_NS_PER_MS);
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_HOVER) != 0u);
    LNV_CHECK((lnv_node_states(ui, txt) & LNV_STATE_HOVER) != 0u);
    LNV_CHECK_EQ_U64(log.count, 2u);
    LNV_CHECK(strcmp(log.items[0], "btn:enter") == 0);
    LNV_CHECK(strcmp(log.items[1], "txt:enter") == 0);

    /* 2. Move from Text to Button padding (5, 5): ONLY Text gets LEAVE; Button gets NO LEAVE/ENTER and stays HOVER! */
    memset(&log, 0, sizeof(log));
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 5.0f, 5.0f, 30 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 30 * LNV_NS_PER_MS);
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_HOVER) != 0u);
    LNV_CHECK((lnv_node_states(ui, txt) & LNV_STATE_HOVER) == 0u);
    LNV_CHECK_EQ_U64(log.count, 1u);
    LNV_CHECK(strcmp(log.items[0], "txt:leave") == 0);

    /* Move back to Text then completely out (500, 500): LEAVE fires deep->shallow (txt then btn). */
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 50.0f, 50.0f, 40 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 40 * LNV_NS_PER_MS);
    memset(&log, 0, sizeof(log));
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 500.0f, 500.0f, 50 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 50 * LNV_NS_PER_MS);
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_HOVER) == 0u);
    LNV_CHECK((lnv_node_states(ui, txt) & LNV_STATE_HOVER) == 0u);
    LNV_CHECK_EQ_U64(log.count, 2u);
    LNV_CHECK(strcmp(log.items[0], "txt:leave") == 0);
    LNV_CHECK(strcmp(log.items[1], "btn:leave") == 0);

    /* 3. Press on Text -> Button & Text are PRESSED; transfer capture to Button -> pressed chain unchanged; UP clears both! */
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, 50.0f, 50.0f, 60 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 60 * LNV_NS_PER_MS);
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_PRESSED) != 0u);
    LNV_CHECK((lnv_node_states(ui, txt) & LNV_STATE_PRESSED) != 0u);

    LNV_CHECK_OK(lnv_node_capture_pointer(ui, btn, 1u));
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_PRESSED) != 0u);
    LNV_CHECK((lnv_node_states(ui, txt) & LNV_STATE_PRESSED) != 0u);

    ev = make_ptr_ev(LNV_EVENT_POINTER_UP, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, 50.0f, 50.0f, 70 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 70 * LNV_NS_PER_MS);
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_PRESSED) == 0u);
    LNV_CHECK((lnv_node_states(ui, txt) & LNV_STATE_PRESSED) == 0u);

    /* 4. Multi-pointer: ptr 10 presses sib1 (125, 25), ptr 11 presses sib2 (175, 25).
          Release ptr 10 -> sib1 cleared, common ancestor `row` & `sib2` STAY PRESSED! */
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 10u, LNV_POINTER_TOUCH, LNV_BUTTON_LEFT, 1u, 125.0f, 25.0f, 80 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 11u, LNV_POINTER_TOUCH, LNV_BUTTON_LEFT, 1u, 175.0f, 25.0f, 85 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 85 * LNV_NS_PER_MS);
    LNV_CHECK((lnv_node_states(ui, row) & LNV_STATE_PRESSED) != 0u);
    LNV_CHECK((lnv_node_states(ui, sib1) & LNV_STATE_PRESSED) != 0u);
    LNV_CHECK((lnv_node_states(ui, sib2) & LNV_STATE_PRESSED) != 0u);

    ev = make_ptr_ev(LNV_EVENT_POINTER_UP, 10u, LNV_POINTER_TOUCH, LNV_BUTTON_LEFT, 1u, 125.0f, 25.0f, 90 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 90 * LNV_NS_PER_MS);
    LNV_CHECK((lnv_node_states(ui, sib1) & LNV_STATE_PRESSED) == 0u);
    LNV_CHECK((lnv_node_states(ui, sib2) & LNV_STATE_PRESSED) != 0u);
    LNV_CHECK((lnv_node_states(ui, row) & LNV_STATE_PRESSED) != 0u);

    ev = make_ptr_ev(LNV_EVENT_POINTER_UP, 11u, LNV_POINTER_TOUCH, LNV_BUTTON_LEFT, 1u, 175.0f, 25.0f, 95 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 95 * LNV_NS_PER_MS);
    LNV_CHECK((lnv_node_states(ui, sib2) & LNV_STATE_PRESSED) == 0u);
    LNV_CHECK((lnv_node_states(ui, row) & LNV_STATE_PRESSED) == 0u);

    /* 5. Hover movement back-and-forth across Text <-> Button padding <-> outside is ZERO heap allocations! */
    for (i = 0u; i < 2u; ++i) {
        int64_t t = (1000 + (int64_t)i * 100) * LNV_NS_PER_MS;
        ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 50.0f, 50.0f, t);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        step_frame(ui, 800.0f, 600.0f, t);
        ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 5.0f, 5.0f, t + 20);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        step_frame(ui, 800.0f, 600.0f, t + 20);
        ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 500.0f, 500.0f, t + 40);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        step_frame(ui, 800.0f, 600.0f, t + 40);
    }
    {
        uint64_t a0 = cas.allocs;
        uint64_t r0 = cas.reallocs;
        for (i = 0u; i < 20u; ++i) {
            int64_t t = (2000 + (int64_t)i * 100) * LNV_NS_PER_MS;
            ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 50.0f, 50.0f, t);
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            step_frame(ui, 800.0f, 600.0f, t);
            ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 5.0f, 5.0f, t + 20);
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            step_frame(ui, 800.0f, 600.0f, t + 20);
            ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 500.0f, 500.0f, t + 40);
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            step_frame(ui, 800.0f, 600.0f, t + 40);
        }
        LNV_CHECK_EQ_U64(cas.allocs - a0, 0u);
        LNV_CHECK_EQ_U64(cas.reallocs - r0, 0u);
    }

    /* 6. Detach/destroy fixes hover & pressed chains cleanly! */
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, 50.0f, 50.0f, 5000 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 5000 * LNV_NS_PER_MS);
    LNV_CHECK((lnv_node_states(ui, txt) & (LNV_STATE_HOVER | LNV_STATE_PRESSED)) == (LNV_STATE_HOVER | LNV_STATE_PRESSED));
    LNV_CHECK((lnv_node_states(ui, btn) & (LNV_STATE_HOVER | LNV_STATE_PRESSED)) == (LNV_STATE_HOVER | LNV_STATE_PRESSED));
    /* Detach txt (which holds capture & hover): txt loses both, btn loses PRESSED and keeps HOVER until pointer leaves! */
    LNV_CHECK_OK(lnv_node_detach(ui, txt));
    LNV_CHECK((lnv_node_states(ui, txt) & (LNV_STATE_HOVER | LNV_STATE_PRESSED)) == 0u);
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_PRESSED) == 0u);
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_HOVER) != 0u);
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 500.0f, 500.0f, 5010 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 5010 * LNV_NS_PER_MS);
    LNV_CHECK((lnv_node_states(ui, btn) & LNV_STATE_HOVER) == 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(cas.live_bytes, 0u);
}

/* ==== 7. Event Queue Total String Bytes & Critical Queue Bounds (RFC-0011 §14) =============== */

/* KI-2293: what the system tells and no control has a use for does not make the interface draw. A display that slows down when nothing moves
 * says so, and the frame made it fast again. */
static void test_not_for_the_interface(void)
{
    static const LnvEventType others[] = {LNV_EVENT_DISPLAYS_CHANGED, LNV_EVENT_CLIPBOARD_CHANGED, LNV_EVENT_FILE_DIALOG, LNV_EVENT_MEDIA_CONTROL,
                                          LNV_EVENT_HOTKEY, LNV_EVENT_AUDIO_ROUTE_CHANGED, LNV_EVENT_GPU_DEVICE_RESTORED};
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiFrameInfo fi;
    LnvUi *ui = NULL;
    LnvEvent ev;
    size_t i;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    memset(&fi, 0, sizeof(fi));
    fi.size = (uint32_t)sizeof(fi);
    fi.width = fi.height = 100.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = LNV_NS_PER_MS;
    for (i = 0u; i < 3u; ++i) {
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        fi.time_ns += 16 * LNV_NS_PER_MS;
    }
    LNV_REQUIRE(!lnv_ui_needs_frame(ui, NULL));
    for (i = 0u; i < LNV_ARRAY_COUNT(others); ++i) {
        memset(&ev, 0, sizeof(ev));
        ev.type = others[i];
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        if (lnv_ui_needs_frame(ui, NULL)) lnv_test_failf(__FILE__, __LINE__, "event 0x%x makes the interface draw", (unsigned)others[i]);
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        fi.time_ns += 16 * LNV_NS_PER_MS;
    }
    for (i = 0u; i < 2u; ++i) {                            /* and what is for it does; "Copy" in the menu of the application is */
        memset(&ev, 0, sizeof(ev));
        ev.type = i == 0u ? LNV_EVENT_POINTER_MOVE : LNV_EVENT_APP_MENU_ACTIVATED;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        fi.time_ns += 16 * LNV_NS_PER_MS;
        LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));
    }
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_queue_string_and_critical_limits(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvEvent ev;
    char *chunk = NULL;
    const size_t chunk_len = 1024u * 1024u; /* 1 MiB */
    uint32_t i;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    /* 1. Total queued string bytes capped at LNV_UI_MAX_STRING_BYTES (16 MiB). */
    chunk = (char *)malloc(chunk_len + 1u);
    LNV_REQUIRE(chunk != NULL);
    memset(chunk, 'a', chunk_len);
    chunk[chunk_len] = '\0';

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_DROP_TEXT;
    ev.u.drop.text = chunk;

    /* 15 * (1 MiB + 1) < 16 MiB -> accepted; 16th exceeds 16 MiB -> LNV_ERR_LIMIT_EXCEEDED! */
    for (i = 0u; i < 15u; ++i) {
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    }
    LNV_CHECK_EQ_INT(lnv_ui_push_event(ui, &ev), LNV_ERR_LIMIT_EXCEEDED);

    /* After lnv_ui_update drains the queue, pushing a 1 MiB string succeeds again. */
    step_frame(ui, 800.0f, 600.0f, 10 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 800.0f, 600.0f, 20 * LNV_NS_PER_MS);
    free(chunk);

    /* 2. Critical UP/CANCEL overflow buffer is also bounded (256 entries). */
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 10.0f, 10.0f, 30 * LNV_NS_PER_MS);
    for (i = 0u; i < LNV_UI_MAX_QUEUED_EVENTS; ++i) {
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    }
    ev = make_ptr_ev(LNV_EVENT_POINTER_UP, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, 10.0f, 10.0f, 40 * LNV_NS_PER_MS);
    for (i = 0u; i < 256u; ++i) {
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    }
    /* 257th critical event must be rejected with LNV_ERR_LIMIT_EXCEEDED! */
    LNV_CHECK_EQ_INT(lnv_ui_push_event(ui, &ev), LNV_ERR_LIMIT_EXCEEDED);
    step_frame(ui, 800.0f, 600.0f, 40 * LNV_NS_PER_MS);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void find_cmd_noop(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    LNV_UNUSED(user);
}

static void test_find_command_scopes_and_disabled(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, parent, child, other;
    LnvNode null_scope = {0u};
    LnvCommand g_save = {0u}, p_save = {0u}, c_save = {0u}, g_dis = {0u}, found = {99u};
    LnvCommandDesc cd = lnv_command_desc_default();

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &parent) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &child) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &other) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, parent));
    LNV_CHECK_OK(lnv_node_append(ui, parent, child));
    LNV_CHECK_OK(lnv_node_append(ui, root, other));

    cd.execute = find_cmd_noop;
    cd.name = "file.save";
    cd.scope = null_scope;
    LNV_REQUIRE(lnv_ui_command_create(ui, &cd, &g_save) == LNV_OK);
    cd.scope = parent;
    LNV_REQUIRE(lnv_ui_command_create(ui, &cd, &p_save) == LNV_OK);
    cd.scope = child;
    LNV_REQUIRE(lnv_ui_command_create(ui, &cd, &c_save) == LNV_OK);

    cd.name = "edit.disabled";
    cd.scope = null_scope;
    LNV_REQUIRE(lnv_ui_command_create(ui, &cd, &g_dis) == LNV_OK);
    lnv_ui_command_set_enabled(ui, g_dis, false);

    /* 1. scope == {0} searches global commands only. */
    LNV_CHECK_OK(lnv_ui_find_command(ui, "file.save", null_scope, &found));
    LNV_CHECK_EQ_U64(found.id, g_save.id);

    /* 2. Nearest ancestor scope wins along chain: child -> c_save, parent -> p_save, other -> global g_save. */
    LNV_CHECK_OK(lnv_ui_find_command(ui, "file.save", child, &found));
    LNV_CHECK_EQ_U64(found.id, c_save.id);
    LNV_CHECK_OK(lnv_ui_find_command(ui, "file.save", parent, &found));
    LNV_CHECK_EQ_U64(found.id, p_save.id);
    LNV_CHECK_OK(lnv_ui_find_command(ui, "file.save", other, &found));
    LNV_CHECK_EQ_U64(found.id, g_save.id);

    /* Destroying c_save causes lookup from child to fall back to parent's p_save! */
    lnv_ui_command_destroy(ui, c_save);
    LNV_CHECK_OK(lnv_ui_find_command(ui, "file.save", child, &found));
    LNV_CHECK_EQ_U64(found.id, p_save.id);

    /* 3. Disabled commands are still found (RFC-0011 §7.4). */
    found.id = 0u;
    LNV_CHECK_OK(lnv_ui_find_command(ui, "edit.disabled", child, &found));
    LNV_CHECK_EQ_U64(found.id, g_dis.id);
    LNV_CHECK(!lnv_ui_command_is_enabled(ui, found));

    /* 4. Missing name returns LNV_ERR_NOT_FOUND and zeroes *out_command. */
    found.id = 12345u;
    LNV_CHECK_EQ_INT(lnv_ui_find_command(ui, "no.such.cmd", child, &found), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_U64(found.id, 0u);

    /* 5. Stale scope node returns LNV_ERR_STALE_HANDLE and zeroes *out_command. */
    lnv_node_destroy(ui, other);
    found.id = 12345u;
    LNV_CHECK_EQ_INT(lnv_ui_find_command(ui, "file.save", other, &found), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_U64(found.id, 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== T5-QA-01 [28#29]: handlers on a node destroyed during a nested dispatch ================== */

typedef struct NestedKill {
    LnvNode inner_target;
    uint32_t first_calls;
    uint32_t second_calls;
} NestedKill;

static void nested_outer_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    NestedKill *k = (NestedKill *)user;
    LNV_UNUSED(ev);
    /* Runs inside the outer dispatch, so the focus change below dispatches FOCUS_GAINED nested. */
    LNV_CHECK_OK(lnv_node_focus(ui, k->inner_target, LNV_FOCUS_PROGRAM));
}

static void nested_first_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    NestedKill *k = (NestedKill *)user;
    k->first_calls++;
    lnv_node_destroy(ui, ev->current);
}

static void nested_second_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    NestedKill *k = (NestedKill *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    k->second_calls++;
}

static void test_nested_dispatch_stops_on_destroyed_node(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassId w_id = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root, outer, inner;
    NestedKill k;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "NestBox";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    wd.focusable = true;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &w_id) == LNV_OK);
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, w_id, &outer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, w_id, &inner) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, outer) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, inner) == LNV_OK);
    step_frame(ui, 400.0f, 300.0f, 10 * LNV_NS_PER_MS);

    memset(&k, 0, sizeof(k));
    k.inner_target = inner;
    LNV_CHECK_OK(lnv_node_on(ui, outer, LNV_UI_EVENT_FOCUS_GAINED, 0u, nested_outer_cb, &k, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, inner, LNV_UI_EVENT_FOCUS_GAINED, 0u, nested_first_cb, &k, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, inner, LNV_UI_EVENT_FOCUS_GAINED, LNV_HANDLER_HANDLED_TOO, nested_second_cb, &k,
                             NULL));

    LNV_CHECK_OK(lnv_node_focus(ui, outer, LNV_FOCUS_PROGRAM));
    LNV_CHECK_EQ_U64(k.first_calls, 1u);
    LNV_CHECK(!lnv_node_is_valid(ui, inner));
    /* Same rule as a top-level dispatch: once the node is destroyed, its other handlers do not run. */
    LNV_CHECK_EQ_U64(k.second_calls, 0u);
    step_frame(ui, 400.0f, 300.0f, 20 * LNV_NS_PER_MS);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* [10#16] Frame timestamps near INT64_MAX must saturate deadline arithmetic to INT64_MAX instead of
   signed integer overflow (UB / negative wraparound). */
static void test_qa_deadline_near_int64_max(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, btn, sw, pb, tf;
    LnvEvent ev;
    int64_t near_max = INT64_MAX - 1000LL;
    int64_t deadline = 0;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);
    root = lnv_ui_root(ui);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SWITCH, &sw) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &pb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_TOOL_TIP, "Hint"));
    LNV_CHECK_OK(lnv_node_append(ui, root, btn));
    LNV_CHECK_OK(lnv_node_append(ui, root, sw));
    LNV_CHECK_OK(lnv_node_append(ui, root, pb));
    LNV_CHECK_OK(lnv_node_append(ui, root, tf));

    step_frame(ui, 400.0f, 300.0f, near_max);

    /* Hover btn to arm tooltip deadline, touch down to arm long-press deadline, toggle Switch,
       arm indeterminate ProgressBar, and focus TextField (caret blink timer). */
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 20.0f, 20.0f, near_max);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 2u, LNV_POINTER_TOUCH, LNV_BUTTON_LEFT, 1u, 20.0f, 20.0f, near_max);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    LNV_CHECK_OK(lnv_node_set_bool(ui, pb, LNV_PROP_INDETERMINATE, true));
    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
    {
        LnvEvent k;
        memset(&k, 0, sizeof(k));
        k.type = LNV_EVENT_KEY_DOWN;
        k.timestamp_ns = near_max;
        k.u.key.key = LNV_KEY_SPACE;
        LNV_CHECK_OK(lnv_node_focus(ui, sw, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_ui_push_event(ui, &k));
    }

    step_frame(ui, 400.0f, 300.0f, near_max);
    /* Saturated deadlines (INT64_MAX > near_max) must NOT wrap negative and trigger an immediate
       extra frame (nor signed-overflow UB under UBSan). */
    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
    LNV_CHECK(deadline == INT64_MAX);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== T7-AND-01 Part 2b: Safe-area insets, IME avoidance & soft-keyboard mirror sync ========== */

typedef struct MobileImeHostSpy_ {
    uint32_t ex_calls;
    uint32_t mirror_calls;
    uint32_t caret_only_calls;
    uint32_t legacy_calls;
    LnvTextInputConfig last_cfg;
    LnvTextInputConfig last_caret_cfg;
    LnvTextInputConfig last_mirror_cfg;
    char last_mirror[LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 1u];
} MobileImeHostSpy_;

static LnvResult mobile_ime_spy_ex_(void *user, LnvViewportId viewport, const LnvTextInputConfig *cfg)
{
    MobileImeHostSpy_ *s = (MobileImeHostSpy_ *)user;
    LNV_UNUSED(viewport);
    if (cfg == NULL) return LNV_ERR_INVALID_ARGUMENT;
    s->ex_calls++;
    s->last_cfg = *cfg;
    if (cfg->enabled && cfg->mirror_utf8 == NULL && cfg->mirror_len == 0u) {
        s->caret_only_calls++;
        s->last_caret_cfg = *cfg;
    } else if (cfg->enabled && cfg->mirror_utf8 != NULL) {
        s->mirror_calls++;
        s->last_mirror_cfg = *cfg;
        if (cfg->mirror_len > 0u) {
            size_t n = cfg->mirror_len <= LNV_TEXT_INPUT_MAX_MIRROR_BYTES ? cfg->mirror_len : LNV_TEXT_INPUT_MAX_MIRROR_BYTES;
            memcpy(s->last_mirror, cfg->mirror_utf8, n);
            s->last_mirror[n] = '\0';
        } else {
            s->last_mirror[0] = '\0';
        }
    } else {
        s->last_mirror[0] = '\0';
    }
    return LNV_OK;
}

static LnvResult mobile_ime_spy_legacy_(void *user, bool enabled, LnvRect caret)
{
    MobileImeHostSpy_ *s = (MobileImeHostSpy_ *)user;
    LNV_UNUSED(enabled);
    LNV_UNUSED(caret);
    s->legacy_calls++;
    return LNV_OK;
}

static void test_mobile_safe_insets_and_ime_pan(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices hs;
    MobileImeHostSpy_ spy;
    LnvNode root, child, tf, pop, sv, sv_col, sv_spacer, sv_tf;
    LnvUiSafeInsets in = lnv_ui_safe_insets_default(), out_in = lnv_ui_safe_insets_default();
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvRect rb, cb, pb;

    memset(&spy, 0, sizeof(spy));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &spy;
    hs.set_text_input = mobile_ime_spy_legacy_;
    hs.set_text_input_ex = mobile_ime_spy_ex_;
    ud.host = &hs;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);

    /* Reject negative / NaN insets and invalid mode. */
    in.safe.top = -1.0f;
    LNV_CHECK_EQ_INT(lnv_ui_set_safe_insets(ui, &in), LNV_ERR_INVALID_ARGUMENT);
    in.safe.top = NAN;
    LNV_CHECK_EQ_INT(lnv_ui_set_safe_insets(ui, &in), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_set_safe_area_mode(ui, 99u), LNV_ERR_INVALID_ARGUMENT);

    in = lnv_ui_safe_insets_default();
    in.safe = lnv_thickness(10.0f, 30.0f, 12.0f, 20.0f);
    in.gesture = lnv_thickness(16.0f, 9.0f, 16.0f, 24.0f);
    in.ime = lnv_thickness(0.0f, 0.0f, 0.0f, 260.0f);
    in.ime_visible = true;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(ui, &in));
    LNV_CHECK_OK(lnv_ui_get_safe_insets(ui, &out_in));
    LNV_CHECK(fabsf(out_in.safe.top - 30.0f) < 0.01f);
    LNV_CHECK(fabsf(out_in.gesture.top - 0.0f) < 0.01f); /* top forced to 0 per RFC-0025 §4.3 */
    LNV_CHECK(out_in.ime_visible);

    /* 1. AUTO mode: root stays full viewport, child insets inside safe area. */
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &child) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tf, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_END));
    LNV_CHECK_OK(lnv_node_append(ui, root, child));
    LNV_CHECK_OK(lnv_node_append(ui, child, tf));
    step_frame(ui, 400.0f, 600.0f, 10 * LNV_NS_PER_MS);

    rb = lnv_node_window_bounds(ui, root);
    cb = lnv_node_window_bounds(ui, child);
    LNV_CHECK(fabsf(rb.x) < 0.01f && fabsf(rb.y) < 0.01f);
    LNV_CHECK(fabsf(rb.w - 400.0f) < 0.01f && fabsf(rb.h - 600.0f) < 0.01f);
    LNV_CHECK(fabsf(cb.x - 10.0f) < 0.5f && fabsf(cb.y - 30.0f) < 0.5f);
    LNV_CHECK(fabsf(cb.w - 378.0f) < 0.5f && fabsf(cb.h - 550.0f) < 0.5f);

    /* Popup always clamped inside safe area & above IME in AUTO mode. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &pop) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, pop, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pop, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
    pd.content = pop;
    pd.anchor = tf;
    pd.placement = LNV_POPUP_BELOW;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    step_frame(ui, 400.0f, 600.0f, 20 * LNV_NS_PER_MS);
    pb = lnv_node_window_bounds(ui, pop);
    LNV_CHECK(pb.x >= 9.5f && pb.x + pb.w <= 388.5f);
    LNV_CHECK(pb.y >= 29.5f && pb.y + pb.h <= 340.5f); /* 600 - 260 IME */

    /* 2. MANUAL mode: child fills full viewport, popup STILL clamped above IME & inside safe area. */
    LNV_CHECK_OK(lnv_ui_set_safe_area_mode(ui, LNV_SAFE_AREA_MANUAL));
    step_frame(ui, 400.0f, 600.0f, 30 * LNV_NS_PER_MS);
    cb = lnv_node_window_bounds(ui, child);
    pb = lnv_node_window_bounds(ui, pop);
    LNV_CHECK(fabsf(cb.x) < 0.5f && fabsf(cb.y) < 0.5f && fabsf(cb.w - 400.0f) < 0.5f && fabsf(cb.h - 600.0f) < 0.5f);
    LNV_CHECK(pb.y >= 29.5f && pb.y + pb.h <= 340.5f);
    lnv_ui_close_popup(ui, pop);

    /* 3. No ScrollView ancestor -> root pans upward (ime_pan_y < 0) and hit-test tracks pan.
     * Also verify resync sends a caret-only update (same revision, no mirror payload) with panned caret_dip.y. */
    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
    {
        uint32_t mirror_before_pan = spy.mirror_calls;
        uint32_t caret_before_pan = spy.caret_only_calls;
        uint64_t rev_before_pan = spy.last_cfg.revision;
        float caret_y_before_pan = spy.last_cfg.caret_dip.y;
        step_frame(ui, 400.0f, 600.0f, 40 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(spy.mirror_calls, mirror_before_pan);
        LNV_CHECK(spy.caret_only_calls > caret_before_pan);
        LNV_CHECK_EQ_U64(spy.last_caret_cfg.revision, rev_before_pan);
        LNV_CHECK(spy.last_caret_cfg.mirror_utf8 == NULL && spy.last_caret_cfg.mirror_len == 0u);
        LNV_CHECK(spy.last_caret_cfg.caret_dip.y < caret_y_before_pan - 100.0f);
    }
    {
        LnvRect tfb = lnv_node_window_bounds(ui, tf);
        LnvNode hit_panned;
        LnvNode hit_old;
        /* Caret bottom was 600; visible_bottom = 600 - 260 - 12 = 328; pan = -272 => tf sits in [288, 328]. */
        hit_panned = lnv_ui_hit_test(ui, lnv_vec2(tfb.x + 20.0f, 308.0f));
        LNV_CHECK_EQ_U64(hit_panned.id, tf.id);
        hit_old = lnv_ui_hit_test(ui, lnv_vec2(tfb.x + 20.0f, 580.0f));
        LNV_CHECK(hit_old.id != tf.id);
    }

    /* Closing soft keyboard restores ime_pan_y to 0 (hit-test returns to [560, 600]). */
    in.ime_visible = false;
    in.ime.bottom = 0.0f;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(ui, &in));
    step_frame(ui, 400.0f, 600.0f, 50 * LNV_NS_PER_MS);
    {
        LnvRect tfb = lnv_node_window_bounds(ui, tf);
        LnvNode hit_restored = lnv_ui_hit_test(ui, lnv_vec2(tfb.x + 20.0f, 580.0f));
        LNV_CHECK_EQ_U64(hit_restored.id, tf.id);
    }

    /* 4. ScrollView ancestor -> temporary bottom pad + scroll_y auto-scroll, then cleared on close. */
    lnv_node_destroy(ui, child);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &sv_col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &sv_spacer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &sv_tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, sv_spacer, LNV_PROP_HEIGHT, lnv_length_dp(520.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv_tf, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv_tf, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, root, sv));
    LNV_CHECK_OK(lnv_node_append(ui, sv, sv_col));
    LNV_CHECK_OK(lnv_node_append(ui, sv_col, sv_spacer));
    LNV_CHECK_OK(lnv_node_append(ui, sv_col, sv_tf));
    step_frame(ui, 400.0f, 600.0f, 60 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_focus(ui, sv_tf, LNV_FOCUS_PROGRAM));
    in.ime_visible = true;
    in.ime.bottom = 260.0f;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(ui, &in));
    step_frame(ui, 400.0f, 600.0f, 70 * LNV_NS_PER_MS);
    {
        LnvValue sv_off;
        LNV_CHECK_OK(lnv_node_get(ui, sv, LNV_PROP_SCROLL_OFFSET, &sv_off));
        LNV_CHECK(sv_off.type == LNV_VALUE_POINT && sv_off.u.vec2.y > 100.0f);
    }
    in.ime_visible = false;
    in.ime.bottom = 0.0f;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(ui, &in));
    step_frame(ui, 400.0f, 600.0f, 80 * LNV_NS_PER_MS);
    {
        LnvValue sv_off;
        LNV_CHECK_OK(lnv_node_get(ui, sv, LNV_PROP_SCROLL_OFFSET, &sv_off));
        LNV_CHECK(sv_off.type == LNV_VALUE_POINT && sv_off.u.vec2.y < 1.0f);
    }

    lnv_node_destroy(ui, pop);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct KbSubmits_ {
    uint32_t count;
    bool take;
} KbSubmits_;

static void kb_on_submit_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    KbSubmits_ *s = (KbSubmits_ *)user;
    LNV_UNUSED(ui);
    s->count += 1u;
    if (s->take) ev->handled = true;
}

static void kb_return_(LnvUi *ui, int64_t *now)
{
    LnvEvent ev;
    *now += 10 * LNV_NS_PER_MS;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = *now;
    ev.u.key.key = LNV_KEY_RETURN;
    (void)lnv_ui_push_event(ui, &ev);
    ev.type = LNV_EVENT_KEY_UP;
    (void)lnv_ui_push_event(ui, &ev);
    step_frame(ui, 400.0f, 300.0f, *now);
}

/* The properties of a text field that a soft keyboard goes by: a change of one while the field has the focus is a new text for it, too, as a
 * keyboard that comes with another layout has let go of the old one. And what the return key does (T7-IOS-01). */
static void test_mobile_keyboard_kind(void)
{
    static const struct {
        uint32_t value;
        LnvTextInputKind kind;
    } kinds[] = { { LNV_PROP_KEYBOARD_EMAIL, LNV_TEXT_INPUT_EMAIL },     { LNV_PROP_KEYBOARD_URL, LNV_TEXT_INPUT_URL },
                  { LNV_PROP_KEYBOARD_NUMBER, LNV_TEXT_INPUT_NUMBER },   { LNV_PROP_KEYBOARD_DECIMAL, LNV_TEXT_INPUT_DECIMAL },
                  { LNV_PROP_KEYBOARD_SEARCH, LNV_TEXT_INPUT_SEARCH },   { LNV_PROP_KEYBOARD_TEXT, LNV_TEXT_INPUT_DEFAULT } };
    static const struct {
        uint32_t value;
        LnvTextInputAction action;
    } keys[] = { { LNV_PROP_ENTER_KEY_DONE, LNV_TEXT_ACTION_DONE }, { LNV_PROP_ENTER_KEY_NEXT, LNV_TEXT_ACTION_NEXT },
                 { LNV_PROP_ENTER_KEY_SEARCH, LNV_TEXT_ACTION_SEARCH }, { LNV_PROP_ENTER_KEY_SEND, LNV_TEXT_ACTION_SEND },
                 { LNV_PROP_ENTER_KEY_GO, LNV_TEXT_ACTION_GO }, { LNV_PROP_ENTER_KEY_DEFAULT, LNV_TEXT_ACTION_DEFAULT } };
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices hs;
    LnvUiSafeInsets in = lnv_ui_safe_insets_default();
    static MobileImeHostSpy_ spy;
    KbSubmits_ submits = { 0u, false };
    LnvNode root, a, b, area;
    int64_t now = 10 * LNV_NS_PER_MS;
    uint64_t rev;
    uint32_t i;

    memset(&spy, 0, sizeof(spy));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &spy;
    hs.set_text_input = mobile_ime_spy_legacy_;
    hs.set_text_input_ex = mobile_ime_spy_ex_;
    ud.host = &hs;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED |
                                                        LNV_WIDGETS_PRO) == LNV_OK);
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &a) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &b) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &area) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, a, LNV_PROP_TEXT, "abc"));
    LNV_CHECK_OK(lnv_node_append(ui, root, a));
    LNV_CHECK_OK(lnv_node_append(ui, root, b));
    LNV_CHECK_OK(lnv_node_append(ui, root, area));
    step_frame(ui, 400.0f, 300.0f, now);
    LNV_CHECK_OK(lnv_node_focus(ui, a, LNV_FOCUS_PROGRAM));
    LNV_CHECK_EQ_INT(spy.last_cfg.kind, LNV_TEXT_INPUT_DEFAULT);
    LNV_CHECK_EQ_INT(spy.last_cfg.action, LNV_TEXT_ACTION_DEFAULT);
    LNV_CHECK(spy.last_cfg.autocorrect);

    for (i = 0u; i < LNV_ARRAY_COUNT(kinds); ++i) {
        rev = spy.last_cfg.revision;
        LNV_CHECK_OK(lnv_node_set_enum(ui, a, LNV_PROP_KEYBOARD, kinds[i].value));
        LNV_CHECK_EQ_INT(spy.last_cfg.kind, kinds[i].kind);
        LNV_CHECK(spy.last_cfg.revision > rev);
        LNV_CHECK_EQ_INT(strcmp(spy.last_mirror, "abc"), 0);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(keys); ++i) {
        LNV_CHECK_OK(lnv_node_set_enum(ui, a, LNV_PROP_ENTER_KEY, keys[i].value));
        LNV_CHECK_EQ_INT(spy.last_cfg.action, keys[i].action);
    }
    LNV_CHECK_OK(lnv_node_set_bool(ui, a, LNV_PROP_AUTOCORRECT, false));
    LNV_CHECK(!spy.last_cfg.autocorrect);
    LNV_CHECK_OK(lnv_node_set_bool(ui, a, LNV_PROP_AUTOCORRECT, true));
    LNV_CHECK(spy.last_cfg.autocorrect);
    /* The eye beside a password: what the keyboard has goes with it at once. */
    LNV_CHECK_OK(lnv_node_set_enum(ui, a, LNV_PROP_KEYBOARD, LNV_PROP_KEYBOARD_EMAIL));
    LNV_CHECK_OK(lnv_node_set_bool(ui, a, LNV_PROP_PASSWORD, true));
    LNV_CHECK_EQ_INT(spy.last_cfg.kind, LNV_TEXT_INPUT_PASSWORD);
    LNV_CHECK(!spy.last_cfg.autocorrect);
    LNV_CHECK_EQ_INT(strcmp(spy.last_mirror, "***"), 0);
    LNV_CHECK_OK(lnv_node_set_bool(ui, a, LNV_PROP_PASSWORD, false));
    LNV_CHECK_EQ_INT(spy.last_cfg.kind, LNV_TEXT_INPUT_EMAIL);
    LNV_CHECK_EQ_INT(strcmp(spy.last_mirror, "abc"), 0);

    /* Without the focus nobody is told. */
    i = spy.ex_calls;
    LNV_CHECK_OK(lnv_node_set_enum(ui, b, LNV_PROP_KEYBOARD, LNV_PROP_KEYBOARD_NUMBER));
    LNV_CHECK_OK(lnv_node_set_bool(ui, area, LNV_PROP_AUTOCORRECT, false));
    LNV_CHECK_EQ_INT(spy.ex_calls, i);

    /* Return: `next` goes on, unless the application has something else in mind. */
    LNV_CHECK_OK(lnv_node_on(ui, a, LNV_UI_EVENT_SUBMIT, 0u, kb_on_submit_, &submits, NULL));
    kb_return_(ui, &now);
    LNV_CHECK_EQ_INT(submits.count, 1);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, a.id);
    LNV_CHECK_OK(lnv_node_set_enum(ui, a, LNV_PROP_ENTER_KEY, LNV_PROP_ENTER_KEY_NEXT));
    submits.take = true;
    kb_return_(ui, &now);
    LNV_CHECK_EQ_INT(submits.count, 2);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, a.id);
    submits.take = false;
    kb_return_(ui, &now);
    LNV_CHECK_EQ_INT(submits.count, 3);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, b.id);
    LNV_CHECK_EQ_INT(spy.last_cfg.kind, LNV_TEXT_INPUT_NUMBER);
    /* `done` puts the soft keyboard away; where there is none the field keeps the focus. */
    LNV_CHECK_OK(lnv_node_set_enum(ui, b, LNV_PROP_ENTER_KEY, LNV_PROP_ENTER_KEY_DONE));
    kb_return_(ui, &now);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, b.id);
    in.ime = lnv_thickness(0.0f, 0.0f, 0.0f, 120.0f);
    in.ime_visible = true;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(ui, &in));
    kb_return_(ui, &now);
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, 0u);
    LNV_CHECK(!spy.last_cfg.enabled);

    LNV_CHECK_OK(lnv_node_focus(ui, area, LNV_FOCUS_PROGRAM));
    LNV_CHECK_EQ_INT(spy.last_cfg.kind, LNV_TEXT_INPUT_MULTILINE);
    LNV_CHECK(!spy.last_cfg.autocorrect);
    LNV_CHECK_OK(lnv_node_set_bool(ui, area, LNV_PROP_AUTOCORRECT, true));
    LNV_CHECK(spy.last_cfg.autocorrect);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* A keyboard takes the accent off a letter, or the letter that it has put behind a joiner: only that goes. */
static void test_mobile_replace_inside_a_letter(void)
{
    static const struct {
        const char *text;
        uint32_t start, end;
        const char *ins, *want;
    } k[4] = {
        {"n\xCC\x83", 1u, 3u, "", "n"},                                                       /* the tilde */
        {"n\xCC\x83", 1u, 3u, "\xCC\x81", "n\xCC\x81"},                                      /* another accent */
        {"\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD", 4u, 8u, "", "\xF0\x9F\x91\x8D"},              /* the skin tone */
        {"\xE0\xB8\x81\xE0\xB8\xB4\xE0\xB9\x88", 6u, 9u, "", "\xE0\xB8\x81\xE0\xB8\xB4"} /* a Thai tone mark */
    };
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices hs;
    MobileImeHostSpy_ spy;
    LnvNode tf;
    LnvEvent ev;
    LnvValue v;
    uint32_t i;

    memset(&spy, 0, sizeof(spy));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &spy;
    hs.set_text_input = mobile_ime_spy_legacy_;
    hs.set_text_input_ex = mobile_ime_spy_ex_;
    ud.host = &hs;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), tf));
    step_frame(ui, 400.0f, 300.0f, 10 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
    for (i = 0u; i < 4u; ++i) {
        LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, k[i].text));
        step_frame(ui, 400.0f, 300.0f, (int64_t)(20u + 20u * i) * LNV_NS_PER_MS);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TEXT_REPLACE;
        ev.timestamp_ns = (int64_t)(30u + 20u * i) * LNV_NS_PER_MS;
        ev.u.text_replace.revision = spy.last_cfg.revision;
        ev.u.text_replace.replace_start = k[i].start;
        ev.u.text_replace.replace_end = k[i].end;
        ev.u.text_replace.selection_start = k[i].start + (uint32_t)strlen(k[i].ins);
        ev.u.text_replace.selection_end = ev.u.text_replace.selection_start;
        ev.u.text_replace.composing_start = -1;
        ev.u.text_replace.composing_end = -1;
        ev.u.text_replace.text = k[i].ins;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        step_frame(ui, 400.0f, 300.0f, (int64_t)(31u + 20u * i) * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_get(ui, tf, LNV_PROP_TEXT, &v));
        LNV_CHECK(v.u.str.ptr != NULL && strcmp(v.u.str.ptr, k[i].want) == 0);
    }
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_mobile_soft_keyboard_mirror(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices hs;
    MobileImeHostSpy_ spy;
    LnvNode root, tf, pwd, ta;
    uint32_t i, calls_before, mirror_before, caret_before;
    float caret_x_before, caret_y_before;
    uint64_t rev;
    LnvValue v;
    LnvEvent ev;

    memset(&spy, 0, sizeof(spy));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &spy;
    hs.set_text_input = mobile_ime_spy_legacy_;
    hs.set_text_input_ex = mobile_ime_spy_ex_;
    ud.host = &hs;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED |
                                                        LNV_WIDGETS_PRO) == LNV_OK);
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &pwd) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_bool(ui, pwd, LNV_PROP_PASSWORD, true));
    LNV_CHECK_OK(lnv_node_set_string(ui, pwd, LNV_PROP_TEXT, "s3cr\xC3\xA9t")); /* 6 codepoints */
    LNV_CHECK_OK(lnv_node_set_int(ui, tf, LNV_PROP_MAX_LENGTH, 25));
    LNV_CHECK_OK(lnv_node_append(ui, root, tf));
    LNV_CHECK_OK(lnv_node_append(ui, root, pwd));
    LNV_CHECK_OK(lnv_node_append(ui, root, ta));
    step_frame(ui, 400.0f, 300.0f, 10 * LNV_NS_PER_MS);

    /* 1. Burst of 20 consecutive same-revision TEXT_REPLACE edits on TextField: 0 drops, 0 mirror echoes,
     * caret-only updates keep the same revision and advance caret_dip.x. */
    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
    rev = spy.last_cfg.revision;
    mirror_before = spy.mirror_calls;
    caret_before = spy.caret_only_calls;
    caret_x_before = spy.last_cfg.caret_dip.x;
    for (i = 0u; i < 20u; ++i) {
        char ch[2] = {(char)('a' + i), '\0'};
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TEXT_REPLACE;
        ev.timestamp_ns = (int64_t)(20u + i) * LNV_NS_PER_MS;
        ev.u.text_replace.revision = rev;
        ev.u.text_replace.replace_start = i;
        ev.u.text_replace.replace_end = i;
        ev.u.text_replace.selection_start = i + 1u;
        ev.u.text_replace.selection_end = i + 1u;
        ev.u.text_replace.composing_start = -1;
        ev.u.text_replace.composing_end = -1;
        ev.u.text_replace.text = ch;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    }
    step_frame(ui, 400.0f, 300.0f, 45 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(spy.mirror_calls, mirror_before); /* same-revision apply never echoes mirror! */
    LNV_CHECK(spy.caret_only_calls > caret_before);
    LNV_CHECK_EQ_U64(spy.last_caret_cfg.revision, rev);
    LNV_CHECK(spy.last_caret_cfg.mirror_utf8 == NULL && spy.last_caret_cfg.mirror_len == 0u);
    LNV_CHECK(spy.last_caret_cfg.caret_dip.x >= caret_x_before);
    LNV_CHECK_OK(lnv_node_get(ui, tf, LNV_PROP_TEXT, &v));
    LNV_CHECK_EQ_U64(v.u.str.len, 20u);
    LNV_CHECK(memcmp(v.u.str.ptr, "abcdefghijklmnopqrst", 20u) == 0);

    /* 1b. Double-insert guard (RFC-0025 §5.2): if a platform mistakenly emits BOTH TEXT_REPLACE and
     * legacy TEXT_INPUT / TEXT_EDITING for the same edit during a mirror session, text is inserted
     * ONCE and revision stays unchanged. */
    mirror_before = spy.mirror_calls;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_REPLACE;
    ev.timestamp_ns = 46 * LNV_NS_PER_MS;
    ev.u.text_replace.revision = rev;
    ev.u.text_replace.replace_start = 20u;
    ev.u.text_replace.replace_end = 20u;
    ev.u.text_replace.selection_start = 22u;
    ev.u.text_replace.selection_end = 22u;
    ev.u.text_replace.composing_start = -1;
    ev.u.text_replace.composing_end = -1;
    ev.u.text_replace.text = "uv";
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_EDITING;
    ev.timestamp_ns = 47 * LNV_NS_PER_MS;
    ev.u.editing.text = "uv";
    ev.u.editing.cursor = 2;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = 48 * LNV_NS_PER_MS;
    ev.u.text.text = "uv";
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 49 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(spy.mirror_calls, mirror_before);
    LNV_CHECK_EQ_U64(spy.last_cfg.revision, rev);
    LNV_CHECK_OK(lnv_node_get(ui, tf, LNV_PROP_TEXT, &v));
    LNV_CHECK_EQ_U64(v.u.str.len, 22u);
    LNV_CHECK(memcmp(v.u.str.ptr, "abcdefghijklmnopqrstuv", 22u) == 0);
    /* Remove "uv" so divergence test below starts at length 20. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_REPLACE;
    ev.timestamp_ns = 50 * LNV_NS_PER_MS;
    ev.u.text_replace.revision = rev;
    ev.u.text_replace.replace_start = 20u;
    ev.u.text_replace.replace_end = 22u;
    ev.u.text_replace.selection_start = 20u;
    ev.u.text_replace.selection_end = 20u;
    ev.u.text_replace.composing_start = -1;
    ev.u.text_replace.composing_end = -1;
    ev.u.text_replace.text = "";
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 51 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(spy.mirror_calls, mirror_before);
    LNV_CHECK_OK(lnv_node_get(ui, tf, LNV_PROP_TEXT, &v));
    LNV_CHECK_EQ_U64(v.u.str.len, 20u);

    /* 2. Divergence (maxLength=25 truncates 8 chars -> 5 accepted): revision bumps & old edit dropped. */
    calls_before = spy.mirror_calls;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_REPLACE;
    ev.u.text_replace.revision = rev;
    ev.u.text_replace.replace_start = 20u;
    ev.u.text_replace.replace_end = 20u;
    ev.u.text_replace.selection_start = 28u;
    ev.u.text_replace.selection_end = 28u;
    ev.u.text_replace.text = "12345678";
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 55 * LNV_NS_PER_MS);
    LNV_CHECK(spy.mirror_calls > calls_before);
    LNV_CHECK(spy.last_cfg.revision > rev);
    LNV_CHECK_OK(lnv_node_get(ui, tf, LNV_PROP_TEXT, &v));
    LNV_CHECK_EQ_U64(v.u.str.len, 25u);

    /* Stale revision edit must be dropped silently. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_REPLACE;
    ev.u.text_replace.revision = rev;
    ev.u.text_replace.replace_start = 0u;
    ev.u.text_replace.replace_end = 5u;
    ev.u.text_replace.text = "XXXXX";
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 65 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_get(ui, tf, LNV_PROP_TEXT, &v));
    LNV_CHECK(memcmp(v.u.str.ptr, "abcde", 5u) == 0);

    /* 3. Password field: mirror is strictly 1:1 '*' per Unicode codepoint (zero plaintext leak). */
    LNV_CHECK_OK(lnv_node_focus(ui, pwd, LNV_FOCUS_PROGRAM));
    LNV_CHECK_EQ_U64(spy.last_cfg.kind, LNV_TEXT_INPUT_PASSWORD);
    LNV_CHECK(!spy.last_cfg.autocorrect);
    LNV_CHECK_EQ_U64(spy.last_cfg.mirror_len, 6u);
    LNV_CHECK(strcmp(spy.last_mirror, "******") == 0);
    rev = spy.last_cfg.revision;
    mirror_before = spy.mirror_calls;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_REPLACE;
    ev.u.text_replace.revision = rev;
    ev.u.text_replace.replace_start = 2u;
    ev.u.text_replace.replace_end = 5u;
    ev.u.text_replace.selection_start = 3u;
    ev.u.text_replace.selection_end = 3u;
    ev.u.text_replace.text = "Z";
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 75 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(spy.mirror_calls, mirror_before);
    LNV_CHECK_OK(lnv_node_get(ui, pwd, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.u.str.len == 4u && memcmp(v.u.str.ptr, "s3Zt", 4u) == 0);
    /* A letter of two bytes in the middle is one place in the mirror; the next letter goes behind it (KI-2261). */
    for (i = 0u; i < 2u; ++i) {
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TEXT_REPLACE;
        ev.u.text_replace.revision = rev;
        ev.u.text_replace.replace_start = ev.u.text_replace.replace_end = 2u + i;
        ev.u.text_replace.selection_start = ev.u.text_replace.selection_end = 3u + i;
        ev.u.text_replace.composing_start = ev.u.text_replace.composing_end = -1;
        ev.u.text_replace.text = i == 0u ? "\xC3\xA9" : "x";
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        step_frame(ui, 400.0f, 300.0f, (76 + (int64_t)i) * LNV_NS_PER_MS);
    }
    LNV_CHECK_EQ_U64(spy.mirror_calls, mirror_before);
    LNV_CHECK_OK(lnv_node_get(ui, pwd, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.u.str.len == 7u && memcmp(v.u.str.ptr, "s3\xC3\xA9" "xZt", 7u) == 0);

    /* 4. TextArea: burst of 20 same-revision TEXT_REPLACE edits (including newline), zero mirror echoes,
     * caret-only update moves caret_dip.y downward, and duplicate TEXT_INPUT is dropped. */
    LNV_CHECK_OK(lnv_node_focus(ui, ta, LNV_FOCUS_PROGRAM));
    LNV_CHECK_EQ_U64(spy.last_cfg.kind, LNV_TEXT_INPUT_MULTILINE);
    rev = spy.last_cfg.revision;
    mirror_before = spy.mirror_calls;
    caret_before = spy.caret_only_calls;
    caret_y_before = spy.last_cfg.caret_dip.y;
    for (i = 0u; i < 20u; ++i) {
        char ch[2] = {(char)(i == 10u ? '\n' : ('A' + i)), '\0'};
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TEXT_REPLACE;
        ev.u.text_replace.revision = rev;
        ev.u.text_replace.replace_start = i;
        ev.u.text_replace.replace_end = i;
        ev.u.text_replace.selection_start = i + 1u;
        ev.u.text_replace.selection_end = i + 1u;
        ev.u.text_replace.text = ch;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    }
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = 90 * LNV_NS_PER_MS;
    ev.u.text.text = "DUP";
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 95 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(spy.mirror_calls, mirror_before);
    LNV_CHECK(spy.caret_only_calls > caret_before);
    LNV_CHECK_EQ_U64(spy.last_caret_cfg.revision, rev);
    LNV_CHECK(spy.last_caret_cfg.mirror_utf8 == NULL && spy.last_caret_cfg.mirror_len == 0u);
    LNV_CHECK(spy.last_caret_cfg.caret_dip.y > caret_y_before + 1.0f);
    LNV_CHECK_OK(lnv_node_get(ui, ta, LNV_PROP_TEXT, &v));
    LNV_CHECK_EQ_U64(v.u.str.len, 20u);
    LNV_CHECK(memcmp(v.u.str.ptr, "ABCDEFGHIJ\nLMNOPQRST", 20u) == 0);

    /* 5. Regression for 42#10: >4096B TextArea mirror reserves headroom (<= 3072B) and
     * mid-document insertions strictly grow length without losing trailing bytes. */
    {
        char doc5k[5201];
        size_t ta_len = 0u;
        uint32_t mid;
        memset(doc5k, 'k', 5200u);
        doc5k[5200u] = '\0';
        LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_text_area_set_text(ui, ta, doc5k, 5200u));
        LNV_CHECK_OK(lnv_node_focus(ui, ta, LNV_FOCUS_PROGRAM));
        LNV_CHECK(spy.last_cfg.mirror_len > 0u);
        LNV_CHECK(spy.last_cfg.mirror_len <= (LNV_TEXT_INPUT_MAX_MIRROR_BYTES * 3u) / 4u);
        rev = spy.last_cfg.revision;
        mid = spy.last_cfg.mirror_len / 2u;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TEXT_REPLACE;
        ev.u.text_replace.revision = rev;
        ev.u.text_replace.replace_start = mid;
        ev.u.text_replace.replace_end = mid;
        ev.u.text_replace.selection_start = mid + 3u;
        ev.u.text_replace.selection_end = mid + 3u;
        ev.u.text_replace.composing_start = -1;
        ev.u.text_replace.composing_end = -1;
        ev.u.text_replace.text = "XYZ";
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        step_frame(ui, 400.0f, 300.0f, 110 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_text_area_byte_length(ui, ta, &ta_len));
        LNV_CHECK_EQ_U64((uint64_t)ta_len, 5203u);
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* The control that has the focus: its text and selection are what the keyboard was told last. */
static void mobile_check_told_(LnvUi *ui, LnvNode node, bool area, const MobileImeHostSpy_ *spy, const char *want, int step)
{
    LnvTextRange sel = {0u, 0u};
    LNV_CHECK_OK(area ? lnv_text_area_get_selection(ui, node, &sel) : lnv_text_field_get_selection(ui, node, &sel));
    if (strcmp(spy->last_mirror, want) != 0 || spy->last_mirror_cfg.selection_start != sel.start_byte ||
        spy->last_mirror_cfg.selection_end != sel.end_byte || spy->last_cfg.revision != spy->last_mirror_cfg.revision) {
        lnv_test_failf(__FILE__, __LINE__, "step %d: the keyboard has \"%s\" %u..%u, the control \"%s\" %u..%u", step, spy->last_mirror,
                       (unsigned)spy->last_mirror_cfg.selection_start, (unsigned)spy->last_mirror_cfg.selection_end, want,
                       (unsigned)sel.start_byte, (unsigned)sel.end_byte);
    }
}

/* ---- What the keyboard writes about a text that is gone (RFC-0025 §5.2, KI-2296) ---- */

typedef struct OldText_ {
    LnvContext *ctx;
    LnvUi *ui;
    LnvUiHostServices hs;
    MobileImeHostSpy_ spy;
    LnvNode node, other;
    bool area, secret;
    int64_t ms;
    const char *when;                                             /* a handler of the application: at this text it sets the other */
    const char *then;
} OldText_;

static void old_set_(OldText_ *o, const char *text)
{
    LNV_CHECK_OK(o->area ? lnv_text_area_set_text(o->ui, o->node, text, strlen(text)) : lnv_node_set_string(o->ui, o->node, LNV_PROP_TEXT, text));
}

static void old_select_(OldText_ *o, uint32_t from, uint32_t to)
{
    LnvTextRange range;
    range.start_byte = from;
    range.end_byte = to;
    LNV_CHECK_OK(o->area ? lnv_text_area_set_selection(o->ui, o->node, range) : lnv_text_field_set_selection(o->ui, o->node, range));
}

static void old_changed_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    OldText_ *o = (OldText_ *)user;
    LnvValue v;
    LNV_UNUSED(ev);
    if (o->when != NULL && lnv_node_get(ui, o->node, LNV_PROP_TEXT, &v) == LNV_OK && strcmp(v.u.str.ptr, o->when) == 0) {
        o->when = NULL;
        old_set_(o, o->then);
    }
}

static bool old_open_(OldText_ *o, uint32_t kind, const char *text)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(o, 0, sizeof(*o));
    o->area = kind == 2u;
    o->secret = kind == 1u;
    o->hs.size = (uint32_t)sizeof(o->hs);
    o->hs.user = &o->spy;
    o->hs.set_text_input = mobile_ime_spy_legacy_;
    o->hs.set_text_input_ex = mobile_ime_spy_ex_;
    ud.host = &o->hs;
    if (lnv_context_create(NULL, &o->ctx) != LNV_OK || lnv_ui_create(o->ctx, &ud, &o->ui) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(o->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_node_create(o->ui, o->area ? LNV_WIDGET_TEXT_AREA : LNV_WIDGET_TEXT_FIELD, &o->node));
    if (o->secret) LNV_CHECK_OK(lnv_node_set_bool(o->ui, o->node, LNV_PROP_PASSWORD, true));
    LNV_CHECK_OK(lnv_node_append(o->ui, lnv_ui_root(o->ui), o->node));
    LNV_CHECK_OK(lnv_node_create(o->ui, LNV_WIDGET_TEXT_FIELD, &o->other));
    LNV_CHECK_OK(lnv_node_append(o->ui, lnv_ui_root(o->ui), o->other));
    LNV_CHECK_OK(lnv_node_on(o->ui, o->node, LNV_UI_EVENT_CHANGE, 0u, old_changed_, o, NULL));
    old_set_(o, text);
    o->ms = 10;
    step_frame(o->ui, 400.0f, 300.0f, o->ms * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_focus(o->ui, o->node, LNV_FOCUS_PROGRAM));
    old_select_(o, UINT32_MAX, UINT32_MAX);
    return true;
}

static void old_close_(OldText_ *o)
{
    lnv_ui_destroy(o->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(o->ctx), 0u);
    lnv_context_destroy(o->ctx);
}

/* The keyboard has the text of `revision`: there the units from `from` to `to` become `text`; then the caret is at `caret`, and what is from
 * `comp` to there is composed. */
static void old_write_(OldText_ *o, uint64_t revision, uint32_t from, uint32_t to, const char *text, uint32_t caret, int32_t comp)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_REPLACE;
    ev.u.text_replace.revision = revision;
    ev.u.text_replace.replace_start = from;
    ev.u.text_replace.replace_end = to;
    ev.u.text_replace.selection_start = ev.u.text_replace.selection_end = caret;
    ev.u.text_replace.composing_start = comp;
    ev.u.text_replace.composing_end = comp >= 0 ? (int32_t)caret : -1;
    ev.u.text_replace.text = text;
    LNV_CHECK_OK(lnv_ui_push_event(o->ui, &ev));
    step_frame(o->ui, 400.0f, 300.0f, ++o->ms * LNV_NS_PER_MS);
}

static void old_press_(OldText_ *o, LnvKey key)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = key;
    LNV_CHECK_OK(lnv_ui_push_event(o->ui, &ev));
    step_frame(o->ui, 400.0f, 300.0f, ++o->ms * LNV_NS_PER_MS);
}

static void old_window_(OldText_ *o, bool has)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = has ? LNV_EVENT_WINDOW_FOCUS_GAINED : LNV_EVENT_WINDOW_FOCUS_LOST;
    LNV_CHECK_OK(lnv_ui_push_event(o->ui, &ev));
    step_frame(o->ui, 400.0f, 300.0f, ++o->ms * LNV_NS_PER_MS);
}

static void old_has_(OldText_ *o, const char *want, int line)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(o->ui, o->node, LNV_PROP_TEXT, &v));
    if (strcmp(v.u.str.ptr, want) != 0) lnv_test_failf(__FILE__, line, "\"%s\", not \"%s\"", v.u.str.ptr, want);
}

/* The control has `want`, with the caret at `caret`; the keyboard has been told of it; `comp`: from there to the caret it goes on composing. */
static void old_expect_(OldText_ *o, const char *want, uint32_t caret, int32_t comp, int line)
{
    const LnvTextInputConfig *c = &o->spy.last_mirror_cfg;
    LnvTextRange sel = {0u, 0u};
    LnvValue v;
    char told[64];
    size_t i, n = 0u;
    uint32_t told_caret = 0u;
    int32_t told_comp = -1;
    LNV_CHECK_OK(lnv_node_get(o->ui, o->node, LNV_PROP_TEXT, &v));
    LNV_CHECK_OK(o->area ? lnv_text_area_get_selection(o->ui, o->node, &sel) : lnv_text_field_get_selection(o->ui, o->node, &sel));
    if (strcmp(v.u.str.ptr, want) != 0 || sel.start_byte != caret || sel.end_byte != caret) {
        lnv_test_failf(__FILE__, line, "\"%s\" %u..%u, not \"%s\" %u", v.u.str.ptr, (unsigned)sel.start_byte, (unsigned)sel.end_byte, want,
                       (unsigned)caret);
    }
    for (i = 0u; want[i] != '\0' && n + 1u < sizeof(told); ++i) {   /* what it is to the keyboard: a password is a star for a character */
        const bool begins = ((uint8_t)want[i] & 0xC0u) != 0x80u;
        if (i == (size_t)caret) told_caret = (uint32_t)n;
        if (comp >= 0 && i == (size_t)comp) told_comp = (int32_t)n;
        if (!o->secret) told[n++] = want[i];
        else if (begins) told[n++] = '*';
    }
    told[n] = '\0';
    if (i == (size_t)caret) told_caret = (uint32_t)n;
    if (strcmp(o->spy.last_mirror, told) != 0 || c->selection_start != told_caret || c->selection_end != told_caret ||
        c->composing_start != told_comp || c->composing_end != (told_comp >= 0 ? (int32_t)told_caret : -1)) {
        lnv_test_failf(__FILE__, line, "the keyboard has \"%s\" %u..%u composing %d..%d", o->spy.last_mirror, (unsigned)c->selection_start,
                       (unsigned)c->selection_end, (int)c->composing_start, (int)c->composing_end);
    }
}
#define OLD_EXPECT(o, want, caret, comp) old_expect_((o), (want), (caret), (comp), __LINE__)

/* The application has set another text, as a chat does after sending. Letters that were typed before the keyboard has heard of that are for
 * the new text: they come where the caret is. */
static void test_mobile_text_typed_after_another_one(void)
{
    static OldText_ o;
    uint32_t kind, before;
    uint64_t rev, empty;
    for (kind = 0u; kind < 3u; ++kind) {                          /* a field, a password, an area */
        /* Three letters after the text was cleared: about the old one, about the empty one, about what was told last. */
        if (!old_open_(&o, kind, "hello")) return;
        rev = o.spy.last_mirror_cfg.revision;
        old_set_(&o, "");
        empty = o.spy.last_mirror_cfg.revision;
        old_write_(&o, rev, 5u, 5u, "a", 6u, -1);
        OLD_EXPECT(&o, "a", 1u, -1);
        old_write_(&o, rev, 6u, 6u, "b", 7u, -1);
        OLD_EXPECT(&o, "ab", 2u, -1);
        old_write_(&o, empty, 0u, 0u, "c", 1u, -1);
        OLD_EXPECT(&o, "abc", 3u, -1);
        before = o.spy.mirror_calls;
        old_write_(&o, o.spy.last_mirror_cfg.revision, 3u, 3u, "d", 4u, -1);
        LNV_CHECK_EQ_U64(o.spy.mirror_calls, before);
        old_write_(&o, rev, 7u, 7u, "z", 8u, -1);                 /* it cannot be that late any more */
        old_has_(&o, "abcd", __LINE__);
        old_set_(&o, "abcd");
        old_select_(&o, 4u, 4u);
        OLD_EXPECT(&o, "abcd", 4u, -1);

        /* What takes something away is about the old text, and all that comes after it, too. The next text counts again. */
        rev = o.spy.last_mirror_cfg.revision;
        old_set_(&o, "");
        empty = o.spy.last_mirror_cfg.revision;
        before = o.spy.mirror_calls;
        old_write_(&o, rev, 3u, 4u, "", 3u, -1);
        old_write_(&o, rev, 3u, 3u, "x", 4u, -1);
        old_write_(&o, rev, 0u, 0u, "", 0u, -1);
        LNV_CHECK_EQ_U64(o.spy.mirror_calls, before);
        OLD_EXPECT(&o, "", 0u, -1);
        old_write_(&o, empty, 0u, 0u, "", 0u, -1);
        OLD_EXPECT(&o, "", 0u, -1);
        old_write_(&o, o.spy.last_mirror_cfg.revision, 0u, 0u, "y", 1u, -1);
        old_set_(&o, "y");
        old_select_(&o, 1u, 1u);
        OLD_EXPECT(&o, "y", 1u, -1);

        /* A new text, and the caret in it. What is selected goes. */
        rev = o.spy.last_mirror_cfg.revision;
        old_set_(&o, "one  \xE4\xBA\x8C");
        old_select_(&o, 4u, 4u);
        old_write_(&o, rev, 1u, 1u, "\xC3\xA9", o.secret ? 2u : 3u, -1);
        OLD_EXPECT(&o, "one \xC3\xA9 \xE4\xBA\x8C", 6u, -1);
        rev = o.spy.last_mirror_cfg.revision;
        old_set_(&o, "one two");
        old_select_(&o, 0u, 3u);
        old_write_(&o, rev, 0u, 0u, "1", 1u, -1);
        OLD_EXPECT(&o, "1 two", 1u, -1);

        /* What is composed goes on from the caret, and what it becomes takes its place. */
        old_set_(&o, "hel");
        old_select_(&o, 3u, 3u);
        rev = o.spy.last_mirror_cfg.revision;
        old_set_(&o, "()");
        old_select_(&o, 1u, 1u);
        old_write_(&o, rev, 3u, 3u, "n", 4u, 0);                  /* the keyboard composes the word that was there as well */
        OLD_EXPECT(&o, "(n)", 2u, 1);
        old_write_(&o, rev, 4u, 4u, "i", 5u, 3);
        OLD_EXPECT(&o, "(ni)", 3u, 1);
        old_write_(&o, rev, 3u, 5u, "\xE4\xBD\xA0", o.secret ? 4u : 6u, -1);
        OLD_EXPECT(&o, "(\xE4\xBD\xA0)", 4u, -1);
        old_write_(&o, rev, 0u, 3u, "H", 1u, -1);                 /* and a correction of the old word is none of these */
        OLD_EXPECT(&o, "(\xE4\xBD\xA0)", 4u, -1);
        old_write_(&o, rev, 3u, 3u, "x", 4u, -1);
        OLD_EXPECT(&o, "(\xE4\xBD\xA0)", 4u, -1);

        /* The application clears it again. */
        old_set_(&o, "hello");
        old_select_(&o, 5u, 5u);
        rev = o.spy.last_mirror_cfg.revision;
        old_set_(&o, "");
        old_write_(&o, rev, 5u, 5u, "a", 6u, -1);
        old_set_(&o, "");
        old_write_(&o, rev, 6u, 6u, "b", 7u, -1);
        OLD_EXPECT(&o, "b", 1u, -1);
        old_write_(&o, rev, 5u, 7u, "AB", 7u, -1);                /* the a is gone */
        OLD_EXPECT(&o, "b", 1u, -1);

        /* A handler clears it: a letter that means something. */
        old_set_(&o, "hello");
        old_select_(&o, 5u, 5u);
        rev = o.spy.last_mirror_cfg.revision;
        o.when = "hello!";
        o.then = "";
        old_write_(&o, rev, 5u, 5u, "!", 6u, -1);
        OLD_EXPECT(&o, "", 0u, -1);
        o.when = "b";
        o.then = "[]";
        old_write_(&o, rev, 6u, 6u, "b", 7u, -1);
        old_select_(&o, 1u, 1u);
        old_write_(&o, rev, 7u, 7u, "c", 8u, -1);
        OLD_EXPECT(&o, "[c]", 2u, -1);

        /* The same text, only the caret is somewhere else: a letter from before that has no place, as ever. */
        rev = o.spy.last_mirror_cfg.revision;
        old_select_(&o, 0u, 0u);
        before = o.spy.mirror_calls;
        old_write_(&o, rev, 2u, 2u, "x", 3u, -1);
        LNV_CHECK_EQ_U64(o.spy.mirror_calls, before);
        OLD_EXPECT(&o, "[c]", 0u, -1);

        /* No room: what has not come cannot be edited either. */
        rev = o.spy.last_mirror_cfg.revision;
        LNV_CHECK_OK(lnv_node_set_int(o.ui, o.node, LNV_PROP_MAX_LENGTH, 4));
        old_set_(&o, "123");
        old_select_(&o, 3u, 3u);
        old_write_(&o, rev, 0u, 0u, "45", 2u, 0);
        OLD_EXPECT(&o, "1234", 4u, -1);

        old_set_(&o, "12");                                       /* now there is room, but nobody knows what is where */
        old_select_(&o, 2u, 2u);
        old_write_(&o, rev, 2u, 2u, "7", 3u, -1);
        OLD_EXPECT(&o, "12", 2u, -1);
        old_write_(&o, rev, 0u, 2u, "6", 1u, -1);
        OLD_EXPECT(&o, "12", 2u, -1);

        /* It is the user who has taken it away, with a key. */
        rev = o.spy.last_mirror_cfg.revision;
        old_press_(&o, LNV_KEY_BACKSPACE);
        old_write_(&o, rev, 2u, 2u, "3", 3u, -1);
        OLD_EXPECT(&o, "13", 2u, -1);

        /* A password counts in another way: nothing from before fits. */
        if (!o.area) {
            rev = o.spy.last_mirror_cfg.revision;
            old_set_(&o, "");
            LNV_CHECK_OK(lnv_node_set_bool(o.ui, o.node, LNV_PROP_PASSWORD, !o.secret));
            LNV_CHECK_OK(lnv_node_set_bool(o.ui, o.node, LNV_PROP_PASSWORD, o.secret));
            old_write_(&o, rev, 2u, 2u, "x", 3u, -1);
            OLD_EXPECT(&o, "", 0u, -1);
        }

        /* The window was away, and the keyboard with it. */
        old_set_(&o, "-");
        rev = o.spy.last_mirror_cfg.revision;
        old_set_(&o, "");
        old_window_(&o, false);
        old_window_(&o, true);
        LNV_CHECK(o.spy.last_mirror_cfg.revision > rev + 1u);
        old_write_(&o, rev, 0u, 0u, "x", 1u, -1);
        OLD_EXPECT(&o, "", 0u, -1);

        /* Another time that it has the focus is another keyboard. */
        rev = o.spy.last_mirror_cfg.revision;
        old_set_(&o, "");
        old_set_(&o, "-");
        old_set_(&o, "");
        LNV_CHECK_OK(lnv_node_focus(o.ui, o.other, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_node_focus(o.ui, o.node, LNV_FOCUS_PROGRAM));
        old_write_(&o, rev, 0u, 0u, "x", 1u, -1);
        OLD_EXPECT(&o, "", 0u, -1);
        old_close_(&o);
    }
}

/* KI-2258: whatever way the application writes into the control that has the focus, the keyboard hears of it. Otherwise it goes on with
 * the text from before, and the places of its next edits are places in that one. */
static void test_mobile_text_from_the_application(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices hs;
    MobileImeHostSpy_ spy;
    LnvNode ta, tf;
    const LnvTextRange all = {0u, UINT32_MAX}, first = {0u, 3u};

    memset(&spy, 0, sizeof(spy));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &spy;
    hs.set_text_input = mobile_ime_spy_legacy_;
    hs.set_text_input_ex = mobile_ime_spy_ex_;
    ud.host = &hs;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), ta));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), tf));
    step_frame(ui, 400.0f, 300.0f, 10 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_node_focus(ui, ta, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_text_area_set_text(ui, ta, "one two", 7u));
    mobile_check_told_(ui, ta, true, &spy, "one two", 1);
    LNV_CHECK_OK(lnv_text_area_set_selection(ui, ta, all));
    mobile_check_told_(ui, ta, true, &spy, "one two", 2);
    LNV_CHECK_OK(lnv_text_area_replace_range(ui, ta, first, "1", 1u));
    mobile_check_told_(ui, ta, true, &spy, "1 two", 3);
    LNV_CHECK_OK(lnv_text_area_undo(ui, ta));
    mobile_check_told_(ui, ta, true, &spy, "one two", 4);
    LNV_CHECK_OK(lnv_text_area_redo(ui, ta));
    mobile_check_told_(ui, ta, true, &spy, "1 two", 5);
    LNV_CHECK_OK(lnv_node_set_string(ui, ta, LNV_PROP_TEXT, "bound"));
    mobile_check_told_(ui, ta, true, &spy, "bound", 6);
    LNV_CHECK_OK(lnv_text_area_set_text(ui, ta, "", 0u));
    mobile_check_told_(ui, ta, true, &spy, "", 7);
    LNV_CHECK_OK(lnv_text_area_set_text(ui, ta, "x", 1u));
    mobile_check_told_(ui, ta, true, &spy, "x", 8);

    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "field"));
    mobile_check_told_(ui, tf, false, &spy, "field", 11);
    LNV_CHECK_OK(lnv_text_field_set_selection(ui, tf, first));
    mobile_check_told_(ui, tf, false, &spy, "field", 12);
    LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, ""));
    mobile_check_told_(ui, tf, false, &spy, "", 13);

    /* A control without the focus is not the keyboard's business. */
    spy.ex_calls = 0u;
    LNV_CHECK_OK(lnv_text_area_set_text(ui, ta, "elsewhere", 9u));
    LNV_CHECK_EQ_U64(spy.ex_calls, 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void mobile_keyboard_writes_(LnvUi *ui, uint64_t revision, uint32_t at, uint32_t end, const char *text, int32_t composing, int64_t ns)
{
    LnvEvent ev;
    const uint32_t caret = at + (uint32_t)strlen(text);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_REPLACE;
    ev.timestamp_ns = ns;
    ev.u.text_replace.revision = revision;
    ev.u.text_replace.replace_start = at;
    ev.u.text_replace.replace_end = end;
    ev.u.text_replace.selection_start = ev.u.text_replace.selection_end = caret;
    ev.u.text_replace.composing_start = composing;
    ev.u.text_replace.composing_end = composing < 0 ? -1 : (int32_t)caret;
    ev.u.text_replace.text = text;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

/* RFC-0025 §5.2: the keyboard has a part of a long text. It gets another part when this one is full or the caret comes near its end, but
 * only when nobody has typed for half a second: what it writes just then is about the old part, and would be lost. */
static void test_mobile_part_of_a_long_text(void)
{
    enum { DOC = 9000, STEP = 40 };
    static char doc[DOC + 1];
    int c;
    memset(doc, 'k', DOC);
    doc[DOC] = '\0';
    for (c = 0; c < 4; ++c) {
        const bool area = (c & 1) != 0, still = (c & 2) != 0;                 /* still: reduced motion, so the caret does not blink */
        const LnvTextRange middle = {DOC / 2, DOC / 2};
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUiHostServices hs;
        MobileImeHostSpy_ spy;
        LnvNode n;
        size_t total = 0u;
        uint32_t i, at, len, calls, typed = 0u;
        int64_t t = 10 * LNV_NS_PER_MS;
        memset(&spy, 0, sizeof(spy));
        memset(&hs, 0, sizeof(hs));
        hs.size = (uint32_t)sizeof(hs);
        hs.user = &spy;
        hs.set_text_input = mobile_ime_spy_legacy_;
        hs.set_text_input_ex = mobile_ime_spy_ex_;
        ud.host = &hs;
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
        lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(ui), still);
        LNV_REQUIRE(lnv_node_create(ui, area ? LNV_WIDGET_TEXT_AREA : LNV_WIDGET_TEXT_FIELD, &n) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), n));
        LNV_CHECK_OK(area ? lnv_text_area_set_text(ui, n, doc, DOC) : lnv_node_set_string(ui, n, LNV_PROP_TEXT, doc));
        LNV_CHECK_OK(area ? lnv_text_area_set_selection(ui, n, middle) : lnv_text_field_set_selection(ui, n, middle));
        step_frame(ui, 400.0f, 300.0f, t);
        LNV_CHECK_OK(lnv_node_focus(ui, n, LNV_FOCUS_PROGRAM));
        len = spy.last_mirror_cfg.mirror_len;
        LNV_CHECK(len > 2000u && len <= LNV_TEXT_INPUT_MAX_MIRROR_BYTES * 3u / 4u);

        /* Somebody types for long, a letter every 100 ms: the part stays the same one, also when it is longer than a new one may be. */
        calls = spy.mirror_calls;
        at = spy.last_mirror_cfg.selection_start;
        while (len < LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 200u) {
            t += 100 * LNV_NS_PER_MS;
            mobile_keyboard_writes_(ui, spy.last_mirror_cfg.revision, at, at, "0123456789012345678901234567890123456789", -1, t);
            at += STEP;
            len += STEP;
            typed += STEP;
            step_frame(ui, 400.0f, 300.0f, t);
        }
        LNV_CHECK_EQ_U64(spy.mirror_calls, calls);
        /* A pause while something is composed is none. */
        t += 100 * LNV_NS_PER_MS;
        mobile_keyboard_writes_(ui, spy.last_mirror_cfg.revision, at, at, "ni", (int32_t)at, t);
        for (i = 0u; i < 20u; ++i) step_frame(ui, 400.0f, 300.0f, t += 100 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(spy.mirror_calls, calls);
        mobile_keyboard_writes_(ui, spy.last_mirror_cfg.revision, at, at + 2u, "N", -1, t);
        at += 1u;
        typed += 1u;
        for (i = 0u; i < 4u; ++i) step_frame(ui, 400.0f, 300.0f, t += 100 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(spy.mirror_calls, calls);
        for (i = 0u; i < 8u; ++i) step_frame(ui, 400.0f, 300.0f, t += 100 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(spy.mirror_calls, calls + 1u);                       /* once */
        LNV_CHECK(spy.last_mirror_cfg.mirror_len <= LNV_TEXT_INPUT_MAX_MIRROR_BYTES * 3u / 4u);
        LNV_CHECK_EQ_U64(spy.last_mirror_cfg.mirror_origin_byte + spy.last_mirror_cfg.selection_end, DOC / 2 + typed);

        /* The interface was busy for a second: what was typed meanwhile comes only now, so nobody can know yet that somebody has stopped. */
        calls = spy.mirror_calls;
        len = spy.last_mirror_cfg.mirror_len;
        at = spy.last_mirror_cfg.selection_start;
        while (len < LNV_TEXT_INPUT_MAX_MIRROR_BYTES) {
            mobile_keyboard_writes_(ui, spy.last_mirror_cfg.revision, at, at, "0123456789012345678901234567890123456789", -1, t);
            at += STEP;
            len += STEP;
            typed += STEP;
        }
        step_frame(ui, 400.0f, 300.0f, t += 1000 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(spy.mirror_calls, calls);
        mobile_keyboard_writes_(ui, spy.last_mirror_cfg.revision, at, at, "0123456789012345678901234567890123456789", -1, t - 900 * LNV_NS_PER_MS);
        typed += STEP;
        step_frame(ui, 400.0f, 300.0f, t += 1000 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(spy.mirror_calls, calls);
        for (i = 0u; i < 12u; ++i) step_frame(ui, 400.0f, 300.0f, t += 100 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(spy.mirror_calls, calls + 1u);
        LNV_CHECK_EQ_U64(spy.last_mirror_cfg.mirror_origin_byte + spy.last_mirror_cfg.selection_end, DOC / 2 + typed);

        /* The keyboard's own cursor comes near the end of the part. */
        calls = spy.mirror_calls;
        len = spy.last_mirror_cfg.mirror_len;
        mobile_keyboard_writes_(ui, spy.last_mirror_cfg.revision, len - 300u, len - 300u, "", -1, t);
        for (i = 0u; i < 12u; ++i) step_frame(ui, 400.0f, 300.0f, t += 100 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(spy.mirror_calls, calls);
        mobile_keyboard_writes_(ui, spy.last_mirror_cfg.revision, len - 100u, len - 100u, "", -1, t);
        at = spy.last_mirror_cfg.mirror_origin_byte + len - 100u;
        for (i = 0u; i < 12u; ++i) step_frame(ui, 400.0f, 300.0f, t += 100 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(spy.mirror_calls, calls + 1u);
        LNV_CHECK_EQ_U64(spy.last_mirror_cfg.mirror_origin_byte + spy.last_mirror_cfg.selection_end, at);
        LNV_CHECK(spy.last_mirror_cfg.mirror_len - spy.last_mirror_cfg.selection_end > 1000u);

        /* Without any pause at all: before the platform has no room for more. */
        calls = spy.mirror_calls;
        len = spy.last_mirror_cfg.mirror_len;
        at = spy.last_mirror_cfg.selection_start;
        while (spy.mirror_calls == calls && len < 3u * LNV_TEXT_INPUT_MAX_MIRROR_BYTES) {
            t += 10 * LNV_NS_PER_MS;
            mobile_keyboard_writes_(ui, spy.last_mirror_cfg.revision, at, at, "0123456789012345678901234567890123456789", -1, t);
            at += STEP;
            len += STEP;
            typed += STEP;
            step_frame(ui, 400.0f, 300.0f, t);
        }
        LNV_CHECK(len > LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 2000u && len < 2u * LNV_TEXT_INPUT_MAX_MIRROR_BYTES);
        LNV_CHECK_EQ_U64(spy.mirror_calls, calls + 1u);

        if (area) {
            LNV_CHECK_OK(lnv_text_area_byte_length(ui, n, &total));
        } else {
            LnvValue v;
            memset(&v, 0, sizeof(v));
            LNV_CHECK_OK(lnv_node_get(ui, n, LNV_PROP_TEXT, &v));
            total = v.u.str.len;
        }
        LNV_CHECK_EQ_U64(total, DOC + typed);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

typedef struct MobileLong_ {
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode n;
    MobileImeHostSpy_ spy;
    int64_t t;
    bool area;
} MobileLong_;

/* A text of `len` letters k that the keyboard has a part of, and the caret at `at`. */
static bool mobile_long_(MobileLong_ *m, bool area, uint32_t len, uint32_t at)
{
    static char doc[9001];
    const LnvTextRange caret = {at, at};
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices hs;
    memset(m, 0, sizeof(*m));
    memset(doc, 'k', len);
    doc[len] = '\0';
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &m->spy;
    hs.set_text_input = mobile_ime_spy_legacy_;
    hs.set_text_input_ex = mobile_ime_spy_ex_;
    ud.host = &hs;
    m->area = area;
    m->t = 10 * LNV_NS_PER_MS;
    if (lnv_context_create(NULL, &m->ctx) != LNV_OK || lnv_ui_create(m->ctx, &ud, &m->ui) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(m->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_node_create(m->ui, area ? LNV_WIDGET_TEXT_AREA : LNV_WIDGET_TEXT_FIELD, &m->n));
    LNV_CHECK_OK(lnv_node_append(m->ui, lnv_ui_root(m->ui), m->n));
    LNV_CHECK_OK(area ? lnv_text_area_set_text(m->ui, m->n, doc, len) : lnv_node_set_string(m->ui, m->n, LNV_PROP_TEXT, doc));
    LNV_CHECK_OK(area ? lnv_text_area_set_selection(m->ui, m->n, caret) : lnv_text_field_set_selection(m->ui, m->n, caret));
    step_frame(m->ui, 400.0f, 300.0f, m->t);
    LNV_CHECK_OK(lnv_node_focus(m->ui, m->n, LNV_FOCUS_PROGRAM));
    return true;
}

static void mobile_long_close_(MobileLong_ *m)
{
    lnv_ui_destroy(m->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(m->ctx), 0u);
    lnv_context_destroy(m->ctx);
}

static void mobile_long_step_(MobileLong_ *m) { step_frame(m->ui, 400.0f, 300.0f, m->t += 100 * LNV_NS_PER_MS); }

/* It says `want` at `at`, `len` bytes in all, and the caret is behind it. */
static bool mobile_long_says_(MobileLong_ *m, uint32_t at, const char *want, size_t len)
{
    static char text[24001];
    LnvTextRange sel = {0u, 0u};
    size_t n = 0u;
    if (m->area) {
        if (lnv_text_area_get_text(m->ui, m->n, 0u, text, sizeof(text), &n) != LNV_OK || lnv_text_area_get_selection(m->ui, m->n, &sel) != LNV_OK) return false;
    } else {
        const char *s = lnv_node_get_string(m->ui, m->n, LNV_PROP_TEXT, &n);
        if (s == NULL || n >= sizeof(text) || lnv_text_field_get_selection(m->ui, m->n, &sel) != LNV_OK) return false;
        memcpy(text, s, n + 1u);
    }
    return n == len && memcmp(text + at, want, strlen(want)) == 0 && sel.start_byte == at + strlen(want) && sel.end_byte == sel.start_byte;
}

/* A letter that comes just when the keyboard is given another part is about the part before. It must not be lost. */
static void test_mobile_letter_as_the_part_moves(void)
{
    enum { DOC = 9000, AT = DOC - 3200 };
    const LnvTextRange end = {5u, 5u};
    int c;
    for (c = 0; c < 2; ++c) {
        MobileLong_ m;
        const LnvTextInputConfig *cfg = &m.spy.last_mirror_cfg;
        LnvTextInputConfig old;
        uint32_t i, at, calls;
        /* The caret near the end of the part, and then nobody types. In any frame of the pause after it a letter may come. */
        for (i = 0u; i < 14u; ++i) {
            uint32_t k;
            LNV_REQUIRE(mobile_long_(&m, c != 0, DOC, AT));
            calls = m.spy.mirror_calls;
            at = cfg->mirror_len - 100u;
            mobile_keyboard_writes_(m.ui, cfg->revision, at, at, "", -1, m.t);
            for (k = 0u; k < i; ++k) mobile_long_step_(&m);
            if (m.spy.mirror_calls != calls) break;                               /* another part, and no letter in its way */
            mobile_keyboard_writes_(m.ui, cfg->revision, at, at, "abc", (int32_t)at, m.t);
            at += cfg->mirror_origin_byte;
            mobile_long_step_(&m);
            LNV_CHECK(mobile_long_says_(&m, at, "abc", DOC + 3u));
            LNV_CHECK_EQ_U64(m.spy.mirror_calls, calls);                           /* and what is composed goes on */
            mobile_long_close_(&m);
        }
        LNV_REQUIRE(i > 5u && i < 14u);

        /* It has another part since, but has not heard of it yet: two letters for the old one. */
        old = *cfg;
        at = old.mirror_len - 100u;
        mobile_keyboard_writes_(m.ui, old.revision, at, at, "", -1, m.t);
        for (i = 0u; i < 14u && cfg->revision == old.revision; ++i) mobile_long_step_(&m);
        LNV_CHECK(cfg->revision != old.revision && cfg->mirror_origin_byte != old.mirror_origin_byte);
        calls = m.spy.mirror_calls;
        mobile_keyboard_writes_(m.ui, old.revision, at, at, "x", (int32_t)at, m.t);
        mobile_keyboard_writes_(m.ui, old.revision, at, at + 1u, "xy", -1, m.t);
        mobile_long_step_(&m);
        at += old.mirror_origin_byte;
        LNV_CHECK(mobile_long_says_(&m, at, "xy", DOC + 2u));
        LNV_CHECK(m.spy.mirror_calls > calls);                                     /* the keyboard hears of them */
        LNV_CHECK_EQ_U64(cfg->mirror_origin_byte + cfg->selection_end, at + 2u);

        /* Once it writes about the new one, the old one is gone. */
        i = cfg->selection_end;
        mobile_keyboard_writes_(m.ui, cfg->revision, i, i, "z", -1, m.t);
        mobile_keyboard_writes_(m.ui, old.revision, 5u, 5u, "wrong", -1, m.t);
        mobile_long_step_(&m);
        LNV_CHECK(mobile_long_says_(&m, at, "xyz", DOC + 3u));
        mobile_long_close_(&m);

        /* When the application has changed the text since, it has no places in it any more: letters go where the caret is (KI-2296). */
        LNV_REQUIRE(mobile_long_(&m, c != 0, DOC, AT));
        old = *cfg;
        at = old.mirror_len - 100u;
        mobile_keyboard_writes_(m.ui, old.revision, at, at, "", -1, m.t);
        for (i = 0u; i < 14u && cfg->revision == old.revision; ++i) mobile_long_step_(&m);
        LNV_CHECK(cfg->revision != old.revision);
        LNV_CHECK_OK(m.area ? lnv_text_area_set_text(m.ui, m.n, "short", 5u) : lnv_node_set_string(m.ui, m.n, LNV_PROP_TEXT, "short"));
        LNV_CHECK_OK(m.area ? lnv_text_area_set_selection(m.ui, m.n, end) : lnv_text_field_set_selection(m.ui, m.n, end));
        mobile_keyboard_writes_(m.ui, old.revision, at, at, "er", -1, m.t);
        mobile_long_step_(&m);
        LNV_CHECK(mobile_long_says_(&m, 0u, "shorter", 7u));
        mobile_keyboard_writes_(m.ui, old.revision, 0u, 2u, "wrong", -1, m.t);
        mobile_long_step_(&m);
        LNV_CHECK(mobile_long_says_(&m, 0u, "shorter", 7u));
        mobile_long_close_(&m);
    }
}

/* More in one frame than the platform has room for: the part is another one in the middle of it. */
static void test_mobile_more_than_a_part_at_once(void)
{
    enum { DOC = 5000, WORDS = 200, WORD = 40 };
    static const char word[] = "0123456789012345678901234567890123456789";
    int c;
    for (c = 0; c < 2; ++c) {
        MobileLong_ m;
        LnvTextInputConfig old;
        uint32_t i, at, first;
        LNV_REQUIRE(mobile_long_(&m, c != 0, DOC, DOC));
        old = m.spy.last_mirror_cfg;
        at = old.selection_end;
        first = old.mirror_origin_byte + at;
        for (i = 0u; i < WORDS; ++i, at += WORD) mobile_keyboard_writes_(m.ui, old.revision, at, at, word, -1, m.t);
        mobile_long_step_(&m);
        for (i = 0u; i + 1u < WORDS; i += 50u) LNV_CHECK(!mobile_long_says_(&m, first + i * WORD, word, DOC + WORDS * WORD));  /* the caret is behind the last */
        LNV_CHECK(mobile_long_says_(&m, first + (WORDS - 1u) * WORD, word, DOC + WORDS * WORD));
        LNV_CHECK_EQ_U64(m.spy.last_mirror_cfg.mirror_origin_byte + m.spy.last_mirror_cfg.selection_end, DOC + WORDS * WORD);
        mobile_long_close_(&m);
    }
}

/* ==== Wheel scroll destroying ScrollView + command disable updating open menus ============== */

typedef struct DestroyScrollModel_ {
    LnvModel base;
    LnvUi *ui;
    LnvNode victim;
    bool armed;
    uint32_t sets;
} DestroyScrollModel_;

static LnvResult dsm_get_(LnvModel *m, const char *path, LnvValue *out)
{
    LNV_UNUSED(m); LNV_UNUSED(path); LNV_UNUSED(out);
    return LNV_ERR_NOT_FOUND;
}
static LnvResult dsm_set_(LnvModel *m, const char *path, const LnvValue *v)
{
    DestroyScrollModel_ *k = (DestroyScrollModel_ *)m;
    LNV_UNUSED(path); LNV_UNUSED(v);
    k->sets++;
    if (k->armed) {
        k->armed = false;
        lnv_node_destroy(k->ui, k->victim);
    }
    return LNV_OK;
}
static LnvResult dsm_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *tok)
{
    LNV_UNUSED(m); LNV_UNUSED(path); LNV_UNUSED(fn); LNV_UNUSED(user);
    *tok = 1u;
    return LNV_OK;
}
static const LnvModelVtbl g_dsm_vtbl_ = {(uint32_t)sizeof(LnvModelVtbl), dsm_get_, dsm_set_, dsm_sub_, NULL};

static void test_wheel_scroll_model_destroys_view(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode sv = {0u}, col = {0u}, item = {0u};
    DestroyScrollModel_ m;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvEvent ev;
    uint32_t i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    memset(&m, 0, sizeof(m));
    m.base.vtbl = &g_dsm_vtbl_;
    m.ui = ui;

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, sv, col));
    for (i = 0u; i < 20u; ++i) {
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &item) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, item, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
        LNV_CHECK_OK(lnv_node_append(ui, col, item));
    }
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), sv));
    bd.path = "y";
    bd.model = &m.base;
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(ui, sv, LNV_PROP_SCROLL_OFFSET, &bd, NULL));
    step_frame(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    m.victim = sv;
    m.armed = true;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = 20 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.x = 20.0f;
    ev.u.pointer.y = 20.0f;
    ev.u.pointer.wheel_y = -1.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);

    LNV_CHECK_EQ_U64(m.sets, 1u);
    LNV_CHECK(!lnv_node_is_valid(ui, sv));

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void ev_cmd_noop_(LnvUi *ui, LnvCommand c, void *user)
{
    LNV_UNUSED(ui); LNV_UNUSED(c); LNV_UNUSED(user);
}

static void check_command_disable_updates_open_menu(bool centered)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode in_tree = {0u}, bar = {0u}, menu = {0u}, item = {0u};
    LnvCommandDesc cd = lnv_command_desc_default();
    LnvCommand cmd = {0u};
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvValue cv;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                        LNV_WIDGETS_EXTENDED) == LNV_OK);

    cd.name = "file.save";
    cd.label = "Save";
    cd.execute = ev_cmd_noop_;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &cmd));
    memset(&cv, 0, sizeof(cv));
    cv.type = LNV_VALUE_COMMAND;
    cv.u.command = cmd;

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &in_tree) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), in_tree));
    LNV_CHECK_OK(lnv_node_set(ui, in_tree, LNV_PROP_COMMAND, &cv));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &bar) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), bar));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU, &menu) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &item) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, menu, item));
    LNV_CHECK_OK(lnv_node_set(ui, item, LNV_PROP_COMMAND, &cv));

    pd.content = menu;
    if (centered) pd.placement = LNV_POPUP_CENTER;
    else pd.anchor = bar;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));

    step_frame(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    lnv_ui_command_set_enabled(ui, cmd, false);
    step_frame(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);

    LNV_CHECK((lnv_node_states(ui, in_tree) & LNV_STATE_DISABLED) != 0u);
    LNV_CHECK((lnv_node_states(ui, item) & LNV_STATE_DISABLED) != 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_command_disable_updates_open_menu(void)
{
    check_command_disable_updates_open_menu(false);
    check_command_disable_updates_open_menu(true);
}

/* ==== Findings #14, #19 (hit_test OOM), and Rule 1 (WINDOW_FOCUS_LOST light-dismiss) ======== */

typedef struct CapEvCount_ {
    uint32_t move, up, click, drag_start, drag_move, drag_end, cancel;
} CapEvCount_;

static void cap_ev_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    CapEvCount_ *c = (CapEvCount_ *)user;
    LNV_UNUSED(ui);
    if (ev->type == LNV_UI_EVENT_POINTER_MOVE) c->move++;
    if (ev->type == LNV_UI_EVENT_POINTER_UP) c->up++;
    if (ev->type == LNV_UI_EVENT_CLICK) c->click++;
    if (ev->type == LNV_UI_EVENT_DRAG_START) c->drag_start++;
    if (ev->type == LNV_UI_EVENT_DRAG_MOVE) c->drag_move++;
    if (ev->type == LNV_UI_EVENT_DRAG_END) c->drag_end++;
    if (ev->type == LNV_UI_EVENT_POINTER_CANCEL) c->cancel++;
}

static void check_captured_control_invalidated_(int how, bool start_drag)
{
    static const LnvUiEventType types[] = {
        LNV_UI_EVENT_POINTER_MOVE, LNV_UI_EVENT_POINTER_UP, LNV_UI_EVENT_CLICK,
        LNV_UI_EVENT_DRAG_START, LNV_UI_EVENT_DRAG_MOVE, LNV_UI_EVENT_DRAG_END,
        LNV_UI_EVENT_POINTER_CANCEL
    };
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode abs_n = {0u}, p = {0u};
    LnvEvent ev;
    CapEvCount_ c;
    LnvStates s1;
    size_t i;

    memset(&c, 0, sizeof(c));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &abs_n) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, p, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, p, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, abs_n, p));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), abs_n));
    for (i = 0u; i < sizeof(types) / sizeof(types[0]); ++i) {
        LNV_CHECK_OK(lnv_node_on(ui, p, types[i], 0u, cap_ev_cb_, &c, NULL));
    }
    step_frame(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.timestamp_ns = 17 * LNV_NS_PER_MS;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.x = 10.0f; ev.u.pointer.y = 10.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = 18 * LNV_NS_PER_MS;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);

    if (start_drag) {
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.timestamp_ns = 34 * LNV_NS_PER_MS;
        ev.u.pointer.button = LNV_BUTTON_NONE;
        ev.u.pointer.clicks = 0u;
        ev.u.pointer.x = 30.0f; ev.u.pointer.y = 10.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        step_frame(ui, 400.0f, 300.0f, 40 * LNV_NS_PER_MS);
    }

    memset(&c, 0, sizeof(c));
    if (how == 0) LNV_CHECK_OK(lnv_node_set_bool(ui, p, LNV_PROP_ENABLED, false));
    if (how == 1) LNV_CHECK_OK(lnv_node_set_enum(ui, p, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_COLLAPSED));
    step_frame(ui, 400.0f, 300.0f, 48 * LNV_NS_PER_MS);
    s1 = lnv_node_states(ui, p);
    LNV_CHECK((s1 & (LNV_STATE_PRESSED | LNV_STATE_HOVER)) == 0u);
    LNV_CHECK_EQ_U64(c.cancel, 1u);
    LNV_CHECK_EQ_U64(c.drag_end, start_drag ? 1u : 0u);

    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.timestamp_ns = 50 * LNV_NS_PER_MS;
    ev.u.pointer.button = LNV_BUTTON_NONE;
    ev.u.pointer.x = 50.0f; ev.u.pointer.y = 10.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.timestamp_ns = 52 * LNV_NS_PER_MS;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 64 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(c.click, 0u);
    LNV_CHECK_EQ_U64(c.drag_start, 0u);
    LNV_CHECK_EQ_U64(c.move, 0u);
    LNV_CHECK_EQ_U64(c.up, 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_captured_control_disabled_or_hidden_cancels(void)
{
    check_captured_control_invalidated_(0, false);
    check_captured_control_invalidated_(1, false);
    check_captured_control_invalidated_(0, true);
    check_captured_control_invalidated_(1, true);
}

static bool g_z_oom_ = false;
static void *z_oom_alloc_(void *user, size_t size, size_t align)
{
    const LnvAllocator *d = (const LnvAllocator *)user;
    return (g_z_oom_ && size >= 1024u) ? NULL : d->alloc(d->user, size, align);
}
static void *z_oom_realloc_(void *user, void *p, size_t o, size_t n, size_t align)
{
    const LnvAllocator *d = (const LnvAllocator *)user;
    return (g_z_oom_ && n > o && n >= 1024u) ? NULL : d->realloc(d->user, p, o, n, align);
}
static void z_oom_free_(void *user, void *p, size_t size, size_t align)
{
    const LnvAllocator *d = (const LnvAllocator *)user;
    d->free(d->user, p, size, align);
}

static void test_hit_test_zorder_oom_fallback(void)
{
    LnvAllocator a;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode ab = {0u}, child = {0u}, hit_oom, hit_ok;
    uint32_t i;

    memset(&a, 0, sizeof(a));
    a.size = (uint32_t)sizeof(a);
    a.alloc = z_oom_alloc_;
    a.realloc = z_oom_realloc_;
    a.free = z_oom_free_;
    a.user = (void *)(uintptr_t)lnv_default_allocator();
    cd.allocator = &a;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &ab) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), ab));
    for (i = 0u; i < 200u; ++i) {
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &child) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, child, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, child, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
        LNV_CHECK_OK(lnv_node_append(ui, ab, child));
    }
    LNV_CHECK_OK(lnv_node_set_int(ui, child, LNV_PROP_Z_INDEX, 1));
    step_frame(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    g_z_oom_ = true;
    hit_oom = lnv_ui_hit_test(ui, lnv_vec2(10.0f, 10.0f));
    g_z_oom_ = false;
    hit_ok = lnv_ui_hit_test(ui, lnv_vec2(10.0f, 10.0f));
    LNV_CHECK_EQ_U64(hit_ok.id, child.id);
    LNV_CHECK_EQ_U64(hit_oom.id, child.id);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void pop_closed_cnt_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    (*(uint32_t *)user)++;
}

static void test_window_focus_lost_closes_light_dismiss_only(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode menu = {0u}, dlg = {0u};
    LnvPopupDesc pd = lnv_popup_desc_default();
    uint32_t menu_closed = 0u, dlg_closed = 0u;
    LnvEvent ev;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC |
                                                        LNV_WIDGETS_EXTENDED) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU, &menu) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DIALOG, &dlg) == LNV_OK);
    LNV_CHECK_OK(lnv_node_on(ui, menu, LNV_UI_EVENT_POPUP_CLOSED, 0u, pop_closed_cnt_cb_, &menu_closed, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, dlg, LNV_UI_EVENT_POPUP_CLOSED, 0u, pop_closed_cnt_cb_, &dlg_closed, NULL));

    pd.content = dlg;
    pd.flags = LNV_POPUP_MODAL | LNV_POPUP_LIGHT_DISMISS;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    pd.content = menu;
    pd.flags = LNV_POPUP_LIGHT_DISMISS;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    step_frame(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_FOCUS_LOST;
    ev.timestamp_ns = 20 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);

    LNV_CHECK_EQ_U64(menu_closed, 1u);
    LNV_CHECK_EQ_U64(dlg_closed, 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== The values that PROPERTY_CHANGED tells ================================================== */

enum { EVP_TEXT, EVP_SHADOW, EVP_FILTER, EVP_BRUSH, EVP_OPACITY, EVP_COUNT };

static LnvPropId evp_prop_(uint32_t p)
{
    static const LnvPropId props[EVP_COUNT] = {LNV_PROP_TEXT, LNV_PROP_BOX_SHADOW, LNV_PROP_FILTER, LNV_PROP_BACKGROUND, LNV_PROP_OPACITY};
    return props[p];
}

/* The value number `k` of each property, which can be told from the others (evp_number_). */
static void evp_set_(LnvUi *ui, LnvNode n, uint32_t p, uint32_t k)
{
    LnvUiShadow sh[3];
    LnvFilterOp op[2];
    LnvGradientStop stops[2];
    LnvPaint paint;
    char text[64];
    LnvValue v;
    memset(sh, 0, sizeof(sh));
    memset(stops, 0, sizeof(stops));
    memset(&v, 0, sizeof(v));
    switch (p) {
    case EVP_TEXT:
        memset(text, 'a', sizeof(text));
        text[0] = (char)('0' + (int)k);
        v = lnv_value_string(text, sizeof(text));
        break;
    case EVP_SHADOW:
        sh[0].blur = (float)k;
        sh[0].color = sh[1].color = sh[2].color = lnv_color8(1, 2, 3, 255);
        v = lnv_value_shadows(sh, 3u);
        break;
    case EVP_FILTER:
        op[0] = lnv_filter_blur((float)k);
        op[1] = lnv_filter_blur(1.0f);
        v = lnv_value_filters(op, 2u);
        break;
    case EVP_BRUSH:
        stops[1].offset = 1.0f;
        stops[0].color = stops[1].color = lnv_color8((uint8_t)k, 2, 3, 255);
        paint = lnv_paint_solid(stops[0].color);
        paint.kind = LNV_PAINT_LINEAR_GRADIENT;
        paint.p1.x = 1.0f;
        paint.stops = stops;
        paint.stop_count = 2u;
        v = lnv_value_brush(paint);
        break;
    default: v = lnv_value_float((float)k / 16.0f); break;
    }
    LNV_CHECK_OK(lnv_node_set(ui, n, evp_prop_(p), &v));
}

static uint32_t evp_number_(uint32_t p, const LnvValue *v)
{
    switch (p) {
    case EVP_TEXT: return v->u.str.len > 0u ? (uint32_t)(v->u.str.ptr[0] - '0') : 0u;
    case EVP_SHADOW: return v->u.shadows.count > 0u ? (uint32_t)v->u.shadows.items[0].blur : 0u;
    case EVP_FILTER: return v->u.filters.count > 0u ? (uint32_t)v->u.filters.items[0].u.blur.sigma_x : 0u;
    case EVP_BRUSH: return v->u.brush.stop_count > 0u ? v->u.brush.stops[0].color.r : 0u;
    default: return (uint32_t)(v->u.f * 16.0f + 0.5f);
    }
}

typedef struct EvpLog {
    uint32_t p;          /* the property that the first handler sets again */
    uint32_t again;      /* to this, 0: no more */
    uint32_t others;     /* when it hears of one property it sets the others: how many times still */
    uint32_t next;
    uint32_t count[EVP_COUNT];
    uint32_t last[EVP_COUNT];
    uint32_t old_was[EVP_COUNT], new_was[EVP_COUNT]; /* as the first handler was told */
} EvpLog;

static uint32_t evp_of_(LnvPropId prop)
{
    uint32_t p;
    for (p = 0u; p < EVP_COUNT && evp_prop_(p) != prop; ++p) {}
    return p;
}

static void evp_first_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    EvpLog *log = (EvpLog *)user;
    const uint32_t p = evp_of_(a->property);
    uint32_t q;
    if (p == EVP_COUNT) return;
    log->old_was[p] = evp_number_(p, &a->old_value);
    log->new_was[p] = evp_number_(p, &a->new_value);
    if (log->again != 0u && p == log->p) {
        const uint32_t k = log->again;
        log->again = 0u;
        evp_set_(ui, ev->target, p, k);
        LNV_CHECK_EQ_U64(evp_number_(p, &a->new_value), log->new_was[p]); /* the values stay as long as the event */
        LNV_CHECK_EQ_U64(evp_number_(p, &a->old_value), log->old_was[p]);
    }
    if (log->others > 0u) {
        log->others--;
        for (q = 0u; q < EVP_COUNT; ++q) {
            if (q != p) evp_set_(ui, ev->target, q, 1u + log->next++ % 9u);
        }
    }
}

static void evp_second_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    EvpLog *log = (EvpLog *)user;
    const uint32_t p = evp_of_(a->property);
    LNV_UNUSED(ui);
    if (p == EVP_COUNT) return;
    LNV_CHECK_EQ_U64(evp_number_(p, &a->old_value), log->old_was[p]);
    LNV_CHECK_EQ_U64(evp_number_(p, &a->new_value), log->new_was[p]);
    LNV_CHECK_EQ_U64(evp_number_(p, &a->old_value), log->last[p]); /* it goes on from what the last event has told */
    log->last[p] = evp_number_(p, &a->new_value);
    log->count[p]++;
}

static LnvUi *evp_open_(EvCountAlloc *counts, LnvAllocator *alloc, LnvContext **out_ctx, LnvNode *out_node, EvpLog *log)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    uint32_t p;
    memset(counts, 0, sizeof(*counts));
    memset(log, 0, sizeof(*log));
    *alloc = lnv_allocator_init();
    alloc->user = counts;
    alloc->alloc = ev_alloc;
    alloc->realloc = ev_realloc;
    alloc->free = ev_free;
    cd.allocator = alloc;
    LNV_CHECK_OK(lnv_context_create(&cd, out_ctx));
    LNV_CHECK_OK(lnv_ui_create(*out_ctx, NULL, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, out_node));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), *out_node));
    for (p = 0u; p < EVP_COUNT; ++p) evp_set_(ui, *out_node, p, log->last[p] = 1u);
    step_frame(ui, 400.0f, 300.0f, 1);
    LNV_CHECK_OK(lnv_node_on(ui, *out_node, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, evp_first_, log, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, *out_node, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, evp_second_, log, NULL));
    return ui;
}

static void evp_close_(EvCountAlloc *counts, LnvContext *ctx, LnvUi *ui)
{
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(counts->live_bytes, 0u);
}

/* A handler sets the property again that it hears of: the values of the event stay what they were for the next one (KI-2064). */
static void test_property_changed_values_stay(void)
{
    uint32_t p, k;
    for (p = 0u; p < EVP_COUNT; ++p) {
        EvCountAlloc counts;
        LnvAllocator alloc;
        LnvContext *ctx = NULL;
        LnvNode n = {0u};
        EvpLog log;
        LnvUi *ui = evp_open_(&counts, &alloc, &ctx, &n, &log);
        log.p = p;
        log.again = 3u;
        evp_set_(ui, n, p, 2u);
        for (k = 2u; k < 5u; ++k) step_frame(ui, 400.0f, 300.0f, (int64_t)k);
        LNV_CHECK_EQ_U64(log.count[p], 2u);
        LNV_CHECK_EQ_U64(log.last[p], 3u);
        evp_close_(&counts, ctx, ui);
        if (lnv_test_current_failed()) {
            printf("  property %u\n", (unsigned)p);
            return;
        }
    }
}

/* The same for one more node after the other: where the changes are kept depends on the handle of the node and on the property, and
 * with so many of them some share a place. */
static void evp_join_up_other_nodes_(LnvUi *ui, uint32_t now)
{
    uint32_t i, round, p, k;
    for (i = 0u; i < 96u && !lnv_test_current_failed(); ++i) {
        LnvNode n = {0u};
        EvpLog log;
        memset(&log, 0, sizeof(log));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &n));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), n));
        for (p = 0u; p < EVP_COUNT; ++p) evp_set_(ui, n, p, log.last[p] = 1u);
        step_frame(ui, 400.0f, 300.0f, (int64_t)now++);
        LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, evp_first_, &log, NULL));
        LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, evp_second_, &log, NULL));
        for (round = 0u; round < 4u; ++round) {
            log.others = 1u + round;
            for (p = 0u; p < EVP_COUNT; ++p) evp_set_(ui, n, p, 1u + (i + round + 2u * p) % 9u);
            for (k = 0u; k < 3u; ++k) step_frame(ui, 400.0f, 300.0f, (int64_t)now++);
            for (p = 0u; p < EVP_COUNT; ++p) {
                LnvValue v;
                LNV_CHECK_OK(lnv_node_get(ui, n, evp_prop_(p), &v));
                LNV_CHECK_EQ_U64(evp_number_(p, &v), log.last[p]);
            }
        }
        if (lnv_test_current_failed()) printf("  node %u\n", (unsigned)i);
        lnv_node_destroy(ui, n);
    }
}

/* Several properties of one node change at once, and again while the events of that are told: for each one the events join up, and
 * the last one tells what is there. */
static void test_property_changed_joins_up(void)
{
    EvCountAlloc counts;
    LnvAllocator alloc;
    LnvContext *ctx = NULL;
    LnvNode n = {0u};
    EvpLog log;
    LnvUi *ui = evp_open_(&counts, &alloc, &ctx, &n, &log);
    uint32_t round, p, k, now = 2u;
    for (round = 0u; round < 12u; ++round) {
        log.others = round % 6u;
        for (p = 0u; p < EVP_COUNT; ++p) {
            if (round < 6u || (round + p) % 2u == 0u) evp_set_(ui, n, p, 1u + (round + 2u * p) % 9u);
        }
        for (k = 0u; k < 4u; ++k) step_frame(ui, 400.0f, 300.0f, (int64_t)now++);
        LNV_CHECK_EQ_U64(log.others, 0u);
        for (p = 0u; p < EVP_COUNT; ++p) {
            LnvValue v;
            LNV_CHECK_OK(lnv_node_get(ui, n, evp_prop_(p), &v));
            LNV_CHECK_EQ_U64(evp_number_(p, &v), log.last[p]);
        }
        if (lnv_test_current_failed()) {
            printf("  round %u\n", (unsigned)round);
            break;
        }
    }
    for (p = 0u; p < EVP_COUNT; ++p) LNV_CHECK(log.count[p] >= 8u);
    evp_join_up_other_nodes_(ui, now);
    evp_close_(&counts, ctx, ui);
}

static void evl_count_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ++*(uint32_t *)user;
}

static LnvResult evl_set_(LnvUi *ui, LnvNode n, float offset)
{
    LnvGradientStop stops[2];
    LnvValue v;
    memset(stops, 0, sizeof(stops));
    stops[0].color.a = 255u;
    stops[1].offset = offset;
    stops[1].color.a = 255u;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush.kind = LNV_PAINT_LINEAR_GRADIENT;
    v.u.brush.p1 = lnv_vec2(10.0f, 10.0f);
    v.u.brush.stops = stops;
    v.u.brush.stop_count = 2u;
    return lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &v);
}

#define EVL_NODES 40u /* more than the hash table has room for at first */

typedef struct EvlAlloc {
    EvCountAlloc counts; /* first: the functions above take it for `user` */
    int64_t left;        /* the allocation after so many fails, that one only; < 0: none */
} EvlAlloc;

static bool evl_fails_(EvlAlloc *s)
{
    return s->left >= 0 && s->left-- == 0;
}

static void *evl_alloc_(void *user, size_t size, size_t align)
{
    return evl_fails_((EvlAlloc *)user) ? NULL : ev_alloc(user, size, align);
}

static void *evl_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    return evl_fails_((EvlAlloc *)user) ? NULL : ev_realloc(user, ptr, old_size, new_size, align);
}

/* Every allocation fails once, those of the changes and those of the update: all events come, or somebody says that one does not
 * (KI-2045). */
/* So many handlers that their list needs memory: those that have not been called are said to be lost. An error of another
 * event is none of this one. */
static void test_property_changed_many_handlers(void)
{
    enum { FEW = 10, MANY = 200 };
    LnvTrackingAllocator t;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvValueChangedEventArgs args;
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode n;
    LnvResult r;
    uint32_t i, events = 0u;
    int64_t when;
    fi.width = 400.0f;
    fi.height = 300.0f;
    lnv_tracking_allocator_init(&t, NULL);
    cd.allocator = &t.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &n));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), n));
    for (i = 0u; i < FEW; ++i) LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, evl_count_, &events, NULL));
    LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_OPACITY, 0.75f));
    step_frame(ui, 400.0f, 300.0f, 1);
    events = 0u;
    LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_OPACITY, 0.5f));
    fi.time_ns = 2;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    lnv_tracking_allocator_fail_after(&t, 0);
    LNV_CHECK_OK(lnv_ui_update(ui)); /* nothing else of this frame needs any */
    lnv_tracking_allocator_fail_after(&t, -1);
    LNV_CHECK_EQ_U64(events, FEW);

    for (i = FEW; i < MANY; ++i) LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, evl_count_, &events, NULL));
    events = 0u;
    LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_OPACITY, 0.25f));
    fi.time_ns = 3;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    lnv_tracking_allocator_fail_after(&t, 0);
    r = lnv_ui_update(ui);
    memset(&args, 0, sizeof(args));
    args.property = LNV_PROP_OPACITY;
    LNV_CHECK_EQ_INT(lnv_ui_dispatch(ui, n, LNV_UI_EVENT_PROPERTY_CHANGED, &args), LNV_ERR_OUT_OF_MEMORY);
    lnv_tracking_allocator_fail_after(&t, -1);
    LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK(events < 2u * MANY);
    LNV_CHECK(lnv_ui_needs_frame(ui, &when));

    events = 0u;
    LNV_CHECK_OK(lnv_node_set_float(ui, n, LNV_PROP_OPACITY, 1.0f));
    fi.time_ns = 4;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(events, MANY);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&t);
}

static void test_property_changed_without_memory(void)
{
    uint32_t way;
    for (way = 0u; way < 2u; ++way) {
        uint32_t said = 0u;
        int64_t fail;
        for (fail = 0;; ++fail) {
            EvlAlloc memory;
            LnvAllocator iface = lnv_allocator_init();
            LnvContextDesc cd = lnv_context_desc_default();
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            LnvContext *ctx = NULL;
            LnvUi *ui = NULL;
            LnvNode n[EVL_NODES];
            LnvResult updated;
            uint32_t i, events = 0u, set = 0u;
            bool enough = false;
            memset(&memory, 0, sizeof(memory));
            memory.left = -1;
            iface.user = &memory;
            iface.alloc = evl_alloc_;
            iface.realloc = evl_realloc_;
            iface.free = ev_free;
            cd.allocator = &iface;
            LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
            LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
            LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
            for (i = 0u; i < EVL_NODES; ++i) {
                LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &n[i]));
                LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), n[i]));
                LNV_CHECK_OK(evl_set_(ui, n[i], 0.5f));
            }
            step_frame(ui, 400.0f, 300.0f, 1);
            for (i = 0u; i < EVL_NODES; ++i) {
                LNV_CHECK_OK(lnv_node_on(ui, n[i], LNV_UI_EVENT_PROPERTY_CHANGED, 0u, evl_count_, &events, NULL));
            }
            if (way == 0u) memory.left = fail;
            for (i = 0u; i < EVL_NODES; ++i) set += evl_set_(ui, n[i], 0.75f) == LNV_OK ? 1u : 0u;
            if (way == 0u) enough = memory.left >= 0;
            memory.left = way == 0u ? -1 : fail;
            fi.width = 400.0f;
            fi.height = 300.0f;
            fi.time_ns = 2;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            updated = lnv_ui_update(ui);
            if (way == 1u) enough = memory.left >= 0;
            memory.left = -1;
            LNV_CHECK(updated == LNV_OK || updated == LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(events <= set);
            LNV_CHECK(events == set || updated == LNV_ERR_OUT_OF_MEMORY);
            if (events < set) {
                int64_t when;
                said++;
                LNV_CHECK(lnv_ui_needs_frame(ui, &when)); /* an application that hears of an error draws the next one */
            }
            /* It is said once, and the next change comes as always. */
            step_frame(ui, 400.0f, 300.0f, 3);
            events = 0u;
            for (i = 0u; i < EVL_NODES; ++i) LNV_CHECK_OK(evl_set_(ui, n[i], 0.25f));
            step_frame(ui, 400.0f, 300.0f, 4);
            LNV_CHECK_EQ_U64(events, EVL_NODES);
            lnv_ui_destroy(ui);
            lnv_context_destroy(ctx);
            LNV_CHECK_EQ_U64(memory.counts.live_bytes, 0u);
            if (lnv_test_current_failed()) {
                printf("  way %u, allocation %d\n", (unsigned)way, (int)fail);
                return;
            }
            if (enough) break;
        }
        LNV_CHECK(said > 0u);
    }
}

typedef struct HoverMutCtx_ {
    LnvNode target;
    LnvNode new_parent;
    int mode;
    int target_enters;
    int panel_leaves;
} HoverMutCtx_;

static void hover_mut_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    HoverMutCtx_ *c = (HoverMutCtx_ *)user;
    LNV_UNUSED(ev);
    if (c->mode == 1) {
        LNV_CHECK_OK(lnv_node_append(ui, c->new_parent, c->target));
    } else {
        LNV_CHECK_OK(lnv_node_detach(ui, c->target));
    }
}

static void hover_count_enter_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    HoverMutCtx_ *c = (HoverMutCtx_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    c->target_enters++;
}

static void hover_count_leave_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    HoverMutCtx_ *c = (HoverMutCtx_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    c->panel_leaves++;
}

/* KI-1263: When POINTER_LEAVE or an ancestor's POINTER_ENTER detaches or moves the new hover target,
 * lnv_uiev_update_hover_ must stop entering the stale chain, leave no stuck LNV_STATE_HOVER on detached
 * or old-chain nodes, and sync tooltip/cursor against the current hovered_node. */
static void test_hover_callback_detaches_or_moves_target(void)
{
    int mode;
    for (mode = 0; mode < 3; ++mode) {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvNode root, row, p0, a, p1, b, p2;
        HoverMutCtx_ hc;
        LnvEvent ev;
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

        root = lnv_ui_root(ui);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p0) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &a) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p2) == LNV_OK);

        LNV_REQUIRE(lnv_node_append(ui, root, row) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, row, p0) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, p0, a) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, row, p1) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, p1, b) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, row, p2) == LNV_OK);

        LNV_CHECK_OK(lnv_node_set_length(ui, a, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, a, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, b, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, b, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, p2, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, p2, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set_string(ui, b, LNV_PROP_TOOL_TIP, "b tip"));

        memset(&hc, 0, sizeof(hc));
        hc.target = b;
        hc.new_parent = p2;
        hc.mode = mode;
        LNV_CHECK_OK(lnv_node_on(ui, b, LNV_UI_EVENT_POINTER_ENTER, 0u, hover_count_enter_cb_, &hc, NULL));
        LNV_CHECK_OK(lnv_node_on(ui, p0, LNV_UI_EVENT_POINTER_LEAVE, 0u, hover_count_leave_cb_, &hc, NULL));
        if (mode == 2) {
            LNV_CHECK_OK(lnv_node_on(ui, p1, LNV_UI_EVENT_POINTER_ENTER, 0u, hover_mut_cb_, &hc, NULL));
        } else {
            LNV_CHECK_OK(lnv_node_on(ui, a, LNV_UI_EVENT_POINTER_LEAVE, 0u, hover_mut_cb_, &hc, NULL));
        }

        step_frame(ui, 600.0f, 300.0f, 10 * LNV_NS_PER_MS);

        /* Hover onto A (50, 50). */
        ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 50.0f, 50.0f, 20 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        step_frame(ui, 600.0f, 300.0f, 20 * LNV_NS_PER_MS);
        LNV_CHECK((lnv_node_states(ui, a) & LNV_STATE_HOVER) != 0u);
        LNV_CHECK((lnv_node_states(ui, p0) & LNV_STATE_HOVER) != 0u);

        /* Move onto B (150, 50): callback detaches or reparents B. */
        ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 150.0f, 50.0f, 30 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        step_frame(ui, 600.0f, 300.0f, 30 * LNV_NS_PER_MS);

        LNV_CHECK_EQ_INT(hc.target_enters, 0);
        LNV_CHECK_EQ_INT(hc.panel_leaves, 1); /* what the pointer had entered hears that it has left, whatever A does */
        LNV_CHECK((lnv_node_states(ui, b) & LNV_STATE_HOVER) == 0u);
        LNV_CHECK((lnv_node_states(ui, p0) & LNV_STATE_HOVER) == 0u);
        {
            int64_t deadline = 0;
            (void)lnv_ui_needs_frame(ui, &deadline);
            LNV_CHECK(deadline == INT64_MAX);
        }

        /* Move pointer to empty space (500, 250): nothing remains hovered. */
        ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, 500.0f, 250.0f, 40 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        step_frame(ui, 600.0f, 300.0f, 40 * LNV_NS_PER_MS);
        LNV_CHECK((lnv_node_states(ui, b) & LNV_STATE_HOVER) == 0u);
        LNV_CHECK((lnv_node_states(ui, p0) & LNV_STATE_HOVER) == 0u);
        LNV_CHECK((lnv_node_states(ui, p1) & LNV_STATE_HOVER) == 0u);
        LNV_CHECK((lnv_node_states(ui, a) & LNV_STATE_HOVER) == 0u);

        if (mode != 1) lnv_node_destroy(ui, b);
        lnv_ui_destroy(ui);
        lnv_context_destroy(ctx);
    }
}

typedef struct TimerSwapCtx_ {
    int mode;
    LnvNode victim;
    int fires_id1;
    int fires_id2;
} TimerSwapCtx_;

static TimerSwapCtx_ g_timer_swap_;

static LnvResult timer_swap_a_init_(const LnvWidgetSelf *self)
{
    LNV_CHECK_OK(lnv_widget_set_timer(self, 1u, 1100 * LNV_NS_PER_MS));
    if (g_timer_swap_.mode != 1) {
        LNV_CHECK_OK(lnv_widget_set_timer(self, 2u, 100 * LNV_NS_PER_MS));
    }
    return LNV_OK;
}

static LnvResult timer_swap_b_init_(const LnvWidgetSelf *self)
{
    LNV_CHECK_OK(lnv_widget_set_timer(self, 2u, 100 * LNV_NS_PER_MS));
    return LNV_OK;
}

static bool timer_swap_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    const LnvTimerEventArgs *ta;
    if (ev->type != LNV_UI_EVENT_TIMER || ev->args == NULL) return false;
    ta = (const LnvTimerEventArgs *)ev->args;
    if (ta->id == 1u) {
        g_timer_swap_.fires_id1++;
        return true;
    }
    if (ta->id == 2u) {
        g_timer_swap_.fires_id2++;
        if (g_timer_swap_.fires_id2 == 1) {
            if (g_timer_swap_.mode == 0) {
                LNV_CHECK_OK(lnv_widget_set_timer(self, 2u, 100 * LNV_NS_PER_MS));
                lnv_widget_cancel_timer(self, 1u);
            } else if (g_timer_swap_.mode == 1) {
                LNV_CHECK_OK(lnv_widget_set_timer(self, 2u, 100 * LNV_NS_PER_MS));
                lnv_node_destroy(self->ui, g_timer_swap_.victim);
            } else {
                LNV_CHECK_OK(lnv_widget_set_timer(self, 1u, 100 * LNV_NS_PER_MS));
            }
        }
        return true;
    }
    return false;
}

/* KI-1264: A timer re-set or updated to a due deadline during a timer handler must wait until the next frame
 * even if another timer is cancelled or its owner node is destroyed in the same handler. */
static void test_timer_reset_and_cancel_waits_for_next_frame(void)
{
    int mode;
    for (mode = 0; mode < 3; ++mode) {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvWidgetClassDesc wd;
        LnvWidgetCallbacks cb_a, cb_b;
        LnvWidgetClassId cls_a = 0u, cls_b = 0u;
        LnvNode na = {0u}, nb = {0u};
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

        memset(&g_timer_swap_, 0, sizeof(g_timer_swap_));
        g_timer_swap_.mode = mode;

        cb_a = lnv_widget_callbacks_init();
        cb_a.init = timer_swap_a_init_;
        cb_a.event = timer_swap_event_;
        wd = lnv_widget_class_desc_default();
        wd.name = "TimerSwapA";
        wd.callbacks = &cb_a;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &cls_a) == LNV_OK);

        cb_b = lnv_widget_callbacks_init();
        cb_b.init = timer_swap_b_init_;
        cb_b.event = timer_swap_event_;
        wd = lnv_widget_class_desc_default();
        wd.name = "TimerSwapB";
        wd.callbacks = &cb_b;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &cls_b) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, cls_a, &na) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), na) == LNV_OK);
        if (mode == 1) {
            g_timer_swap_.victim = na;
            LNV_REQUIRE(lnv_node_create(ui, cls_b, &nb) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), nb) == LNV_OK);
        }

        /* Frame 1 at 100ms: only the pre-existing due timer (id 2) fires once. */
        step_frame(ui, 200.0f, 100.0f, 100 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_INT(g_timer_swap_.fires_id2, 1);
        LNV_CHECK_EQ_INT(g_timer_swap_.fires_id1, 0);

        /* Frame 2 at 116ms: the re-set/updated timer fires now. */
        step_frame(ui, 200.0f, 100.0f, 116 * LNV_NS_PER_MS);
        if (mode == 2) {
            LNV_CHECK_EQ_INT(g_timer_swap_.fires_id1, 1);
            LNV_CHECK_EQ_INT(g_timer_swap_.fires_id2, 1);
        } else {
            LNV_CHECK_EQ_INT(g_timer_swap_.fires_id2, 2);
            LNV_CHECK_EQ_INT(g_timer_swap_.fires_id1, 0);
        }

        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

typedef struct ImePanPosLog_ {
    uint32_t down_count;
    uint32_t move_count;
    uint32_t up_count;
    LnvVec2 down_pos;
    LnvVec2 move_pos;
    LnvVec2 up_pos;
} ImePanPosLog_;

static void ime_pan_pos_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    ImePanPosLog_ *log = (ImePanPosLog_ *)user;
    (void)ui;
    if (ev->type == LNV_UI_EVENT_POINTER_DOWN) {
        log->down_count++;
        log->down_pos = ev->position;
    } else if (ev->type == LNV_UI_EVENT_POINTER_MOVE) {
        log->move_count++;
        log->move_pos = ev->position;
    } else if (ev->type == LNV_UI_EVENT_POINTER_UP) {
        log->up_count++;
        log->up_pos = ev->position;
    }
}

/* KI-2140: When IME pans the main tree up (ime_pan_y < 0), event->position must reflect the panned
 * visual origin (touch - visual_window_origin), while popups remain un-panned. */
static void test_ime_pan_pointer_position(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices hs;
    MobileImeHostSpy_ spy;
    LnvNode root, col, spacer, target, tf, pop;
    LnvUiSafeInsets in = lnv_ui_safe_insets_default();
    LnvPopupDesc pd = lnv_popup_desc_default();
    ImePanPosLog_ tlog, plog;
    LnvRect tb, pb;
    LnvEvent ev;
    float caret_before_pan, pan_y;

    memset(&spy, 0, sizeof(spy));
    memset(&hs, 0, sizeof(hs));
    hs.size = (uint32_t)sizeof(hs);
    hs.user = &spy;
    hs.set_text_input = mobile_ime_spy_legacy_;
    hs.set_text_input_ex = mobile_ime_spy_ex_;
    ud.host = &hs;

    memset(&tlog, 0, sizeof(tlog));
    memset(&plog, 0, sizeof(plog));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_safe_area_mode(ui, LNV_SAFE_AREA_MANUAL));

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &spacer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &target) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, spacer, LNV_PROP_HEIGHT, lnv_length_dp(480.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, target, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, target, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, target, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tf, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    LNV_CHECK_OK(lnv_node_append(ui, col, spacer));
    LNV_CHECK_OK(lnv_node_append(ui, col, target));
    LNV_CHECK_OK(lnv_node_append(ui, col, tf));

    LNV_CHECK_OK(lnv_node_on(ui, tf, LNV_UI_EVENT_POINTER_DOWN, LNV_HANDLER_HANDLED_TOO, ime_pan_pos_cb_, &tlog, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, tf, LNV_UI_EVENT_POINTER_MOVE, LNV_HANDLER_HANDLED_TOO, ime_pan_pos_cb_, &tlog, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, tf, LNV_UI_EVENT_POINTER_UP, LNV_HANDLER_HANDLED_TOO, ime_pan_pos_cb_, &tlog, NULL));

    step_frame(ui, 400.0f, 600.0f, 10 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
    caret_before_pan = spy.last_cfg.caret_dip.y;
    in.ime = lnv_thickness(0.0f, 0.0f, 0.0f, 260.0f);
    in.ime_visible = true;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(ui, &in));
    step_frame(ui, 400.0f, 600.0f, 20 * LNV_NS_PER_MS);

    pan_y = spy.last_caret_cfg.caret_dip.y - caret_before_pan;
    LNV_REQUIRE(pan_y < -100.0f);
    tb = lnv_node_window_bounds(ui, tf);
    LNV_REQUIRE(lnv_ui_hit_test(ui, lnv_vec2(tb.x + 35.0f, tb.y + pan_y + 17.0f)).id == tf.id);

    /* Touch TextArea at visual position (tb.x + 35, tb.y + pan_y + 17), move to (+60, +29), release. */
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, tb.x + 35.0f,
                     tb.y + pan_y + 17.0f, 30 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 600.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(tlog.down_count, 1u);
    LNV_CHECK_NEAR(tlog.down_pos.x, 35.0f, 0.01f);
    LNV_CHECK_NEAR(tlog.down_pos.y, 17.0f, 0.01f);

    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 0u, tb.x + 60.0f,
                     tb.y + pan_y + 29.0f, 40 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 600.0f, 42 * LNV_NS_PER_MS);
    LNV_CHECK(tlog.move_count >= 1u);
    LNV_CHECK_NEAR(tlog.move_pos.x, 60.0f, 0.01f);
    LNV_CHECK_NEAR(tlog.move_pos.y, 29.0f, 0.01f);

    ev = make_ptr_ev(LNV_EVENT_POINTER_UP, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 0u, tb.x + 60.0f,
                     tb.y + pan_y + 29.0f, 50 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 600.0f, 52 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(tlog.up_count, 1u);
    LNV_CHECK_NEAR(tlog.up_pos.x, 60.0f, 0.01f);
    LNV_CHECK_NEAR(tlog.up_pos.y, 29.0f, 0.01f);

    /* Popup over the panned tree is NOT panned: local position equals touch - popup window bounds. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &pop) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, pop, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pop, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_on(ui, pop, LNV_UI_EVENT_POINTER_DOWN, 0u, ime_pan_pos_cb_, &plog, NULL));
    pd.content = pop;
    pd.anchor = tf;
    pd.placement = LNV_POPUP_BELOW;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    step_frame(ui, 400.0f, 600.0f, 60 * LNV_NS_PER_MS);
    pb = lnv_node_window_bounds(ui, pop);

    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 2u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, pb.x + 25.0f, pb.y + 15.0f,
                     70 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 600.0f, 72 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(plog.down_count, 1u);
    LNV_CHECK_NEAR(plog.down_pos.x, 25.0f, 0.01f);
    LNV_CHECK_NEAR(plog.down_pos.y, 15.0f, 0.01f);
    lnv_ui_close_popup(ui, pop);

    /* Also verify an un-focused panned sibling Panel receives accurate POINTER_DOWN position. */
    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
    step_frame(ui, 400.0f, 600.0f, 80 * LNV_NS_PER_MS);
    memset(&tlog, 0, sizeof(tlog));
    LNV_CHECK_OK(lnv_node_on(ui, target, LNV_UI_EVENT_POINTER_DOWN, 0u, ime_pan_pos_cb_, &tlog, NULL));
    tb = lnv_node_window_bounds(ui, target);
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 3u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, tb.x + 12.0f,
                     tb.y + pan_y + 23.0f, 90 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 600.0f, 92 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(tlog.down_count, 1u);
    LNV_CHECK_NEAR(tlog.down_pos.x, 12.0f, 0.01f);
    LNV_CHECK_NEAR(tlog.down_pos.y, 23.0f, 0.01f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct DetachCancelLog_ {
    uint32_t cancel_count;
    uint32_t drag_end_count;
    bool destroy_on_cancel;
    LnvNode target;
} DetachCancelLog_;

static void detach_cancel_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DetachCancelLog_ *log = (DetachCancelLog_ *)user;
    if (ev->type == LNV_UI_EVENT_POINTER_CANCEL) {
        log->cancel_count++;
        if (log->destroy_on_cancel && log->target.id != 0u) {
            lnv_node_destroy(ui, log->target);
        }
    } else if (ev->type == LNV_UI_EVENT_DRAG_END) {
        log->drag_end_count++;
    }
}

/* KI-362: Detaching or reparenting a pressed/dragging control must emit POINTER_CANCEL (+ DRAG_END if dragging)
 * so widgets like Slider clear internal drag state; destroying must still stay silent (KI-2125). */
static void test_detached_or_reparented_control_cancels(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, box_a, box_b, slider, victim;
    DetachCancelLog_ slog, vlog;
    LnvRect sb, vb;
    LnvEvent ev;
    LnvValue val;
    double after_reparent_val;

    memset(&slog, 0, sizeof(slog));
    memset(&vlog, 0, sizeof(vlog));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    root = lnv_ui_root(ui);
    {
        LnvNode col;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &box_a) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &box_b) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, box_a, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, box_b, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SLIDER, &slider) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, slider, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, slider, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
        LNV_CHECK_OK(lnv_node_set_enum(ui, slider, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
        LNV_CHECK_OK(lnv_node_set_enum(ui, slider, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
        LNV_CHECK_OK(lnv_node_append(ui, root, col));
        LNV_CHECK_OK(lnv_node_append(ui, col, box_a));
        LNV_CHECK_OK(lnv_node_append(ui, col, box_b));
        LNV_CHECK_OK(lnv_node_append(ui, box_a, slider));
    }
    LNV_CHECK_OK(lnv_node_on(ui, slider, LNV_UI_EVENT_POINTER_CANCEL, LNV_HANDLER_HANDLED_TOO, detach_cancel_cb_, &slog, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, slider, LNV_UI_EVENT_DRAG_END, LNV_HANDLER_HANDLED_TOO, detach_cancel_cb_, &slog, NULL));

    step_frame(ui, 400.0f, 300.0f, 10 * LNV_NS_PER_MS);
    sb = lnv_node_window_bounds(ui, slider);

    /* 1. Press and drag Slider past threshold, then reparent to box_b. */
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, sb.x + 20.0f, sb.y + 16.0f,
                     20 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 0u, sb.x + 100.0f, sb.y + 16.0f,
                     30 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_node_get(ui, slider, LNV_PROP_VALUE, &val));
    LNV_REQUIRE(val.u.f > 20.0f && val.u.f < 80.0f);
    LNV_CHECK_OK(lnv_node_append(ui, box_b, slider));
    LNV_CHECK_EQ_U64(slog.cancel_count, 1u);
    LNV_CHECK_EQ_U64(slog.drag_end_count, 1u);
    step_frame(ui, 400.0f, 300.0f, 40 * LNV_NS_PER_MS);

    LNV_CHECK_OK(lnv_node_get(ui, slider, LNV_PROP_VALUE, &val));
    after_reparent_val = val.u.f;
    sb = lnv_node_window_bounds(ui, slider);
    /* Moving mouse without pressing must NOT keep dragging the reparented slider. */
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, sb.x + 190.0f, sb.y + 16.0f,
                     50 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 52 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_get(ui, slider, LNV_PROP_VALUE, &val));
    LNV_CHECK_NEAR(val.u.f, (float)after_reparent_val, 0.001f);

    /* 2. Detaching a dragging node whose POINTER_CANCEL destroys itself must not crash or emit DRAG_END. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &victim) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, victim, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, victim, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, victim, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(ui, victim, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_END));
    LNV_CHECK_OK(lnv_node_append(ui, box_a, victim));
    vlog.destroy_on_cancel = true;
    vlog.target = victim;
    LNV_CHECK_OK(lnv_node_on(ui, victim, LNV_UI_EVENT_POINTER_CANCEL, 0u, detach_cancel_cb_, &vlog, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, victim, LNV_UI_EVENT_DRAG_END, 0u, detach_cancel_cb_, &vlog, NULL));
    step_frame(ui, 400.0f, 300.0f, 60 * LNV_NS_PER_MS);
    vb = lnv_node_window_bounds(ui, victim);
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 2u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, vb.x + 10.0f, vb.y + 10.0f,
                     70 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 2u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 0u, vb.x + 80.0f, vb.y + 10.0f,
                     80 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 82 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_detach(ui, victim));
    LNV_CHECK_EQ_U64(vlog.cancel_count, 1u);
    LNV_CHECK_EQ_U64(vlog.drag_end_count, 0u);

    /* 3. Destroying a dragging node must NOT emit POINTER_CANCEL or DRAG_END (KI-2125). */
    memset(&slog, 0, sizeof(slog));
    sb = lnv_node_window_bounds(ui, slider);
    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 3u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, sb.x + 20.0f, sb.y + 16.0f,
                     90 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev = make_ptr_ev(LNV_EVENT_POINTER_MOVE, 3u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 0u, sb.x + 120.0f, sb.y + 16.0f,
                     100 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 400.0f, 300.0f, 102 * LNV_NS_PER_MS);
    lnv_node_destroy(ui, slider);
    LNV_CHECK_EQ_U64(slog.cancel_count, 0u);
    LNV_CHECK_EQ_U64(slog.drag_end_count, 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct UpDragState_ {
    uint32_t up_count;
    uint32_t click_count;
    LnvResult start_res;
} UpDragState_;

static void up_drag_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    UpDragState_ *st = (UpDragState_ *)user;
    if (ev->type == LNV_UI_EVENT_POINTER_UP) {
        LnvUiDragDesc desc = lnv_ui_drag_desc_default();
        desc.allowed = LNV_DRAG_ACTION_COPY;
        desc.flags = LNV_UI_DRAG_STAY_INSIDE;
        st->up_count++;
        st->start_res = lnv_ui_start_drag(ui, ev->target, &desc);
    } else if (ev->type == LNV_UI_EVENT_CLICK) {
        st->click_count++;
    }
}

/* KI-2132: Calling lnv_ui_start_drag during POINTER_UP must fail with LNV_ERR_PRECONDITION
 * instead of leaving a hanging drag until the next click. */
static void test_start_drag_during_pointer_up_fails(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, box;
    UpDragState_ st;
    LnvRect rb;
    LnvEvent ev;

    memset(&st, 0, sizeof(st));
    st.start_res = LNV_OK;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_drag_drop(ui, NULL) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, box, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, box, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, box, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(ui, box, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_append(ui, root, box));
    LNV_CHECK_OK(lnv_node_on(ui, box, LNV_UI_EVENT_POINTER_UP, 0u, up_drag_cb_, &st, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, box, LNV_UI_EVENT_CLICK, 0u, up_drag_cb_, &st, NULL));

    step_frame(ui, 300.0f, 200.0f, 10 * LNV_NS_PER_MS);
    rb = lnv_node_window_bounds(ui, box);

    ev = make_ptr_ev(LNV_EVENT_POINTER_DOWN, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, rb.x + 20.0f, rb.y + 20.0f,
                     20 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev = make_ptr_ev(LNV_EVENT_POINTER_UP, 1u, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 0u, rb.x + 20.0f, rb.y + 20.0f,
                     30 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_frame(ui, 300.0f, 200.0f, 32 * LNV_NS_PER_MS);

    LNV_CHECK_EQ_U64(st.up_count, 1u);
    LNV_CHECK_EQ_INT(st.start_res, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_U64(st.click_count, 1u);
    LNV_CHECK((lnv_node_states(ui, box) & LNV_STATE_PRESSED) == 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Handlers that take the tree apart ====================================================== */

/* Three pointers go up and down at random, and whatever hears of it destroys nodes, moves them, opens and closes popups, resets the
 * list, captures. There is nothing to compare: the sanitizers and the count of live objects say whether it went well. */
#define RE_NODES 26u
#define RE_RUNS 40u
#define RE_FRAMES 60u

typedef struct RandomEvents_ {
    LnvListModel model;
    LnvUi *ui;
    LnvNode node[RE_NODES];
    LnvNode list; /* the one with `model` */
    LnvListModelChangedFn changed;
    void *changed_user;
    uint32_t rows, rng, depth, popups, heard;
} RandomEvents_;

static void re_disturb_(RandomEvents_ *w);

static uint32_t re_below_(RandomEvents_ *w, uint32_t n)
{
    w->rng ^= w->rng << 13;
    w->rng ^= w->rng >> 17;
    w->rng ^= w->rng << 5;
    return w->rng % n;
}

static uint32_t re_count_(const LnvListModel *model) { return ((const RandomEvents_ *)model)->rows; }

static LnvResult re_subscribe_(LnvListModel *model, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    RandomEvents_ *w = (RandomEvents_ *)model;
    w->changed = fn;
    w->changed_user = user;
    *out_token = 1u;
    return LNV_OK;
}

static void re_unsubscribe_(LnvListModel *model, uint64_t token)
{
    LNV_UNUSED(token);
    ((RandomEvents_ *)model)->changed = NULL;
}

static const LnvListModelVtbl g_re_model_ = {(uint32_t)sizeof(LnvListModelVtbl), re_count_, NULL, NULL, NULL, re_subscribe_, re_unsubscribe_};

static void re_heard_(LnvUi *ui, LnvUiEvent *event, void *user)
{
    RandomEvents_ *w = (RandomEvents_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(event);
    w->heard++;
    if (w->depth >= 4u || re_below_(w, 6u) != 0u) return;
    w->depth++;
    re_disturb_(w);
    w->depth--;
}

static void re_listen_(RandomEvents_ *w, LnvNode node)
{
    static const LnvUiEventType types[] = {
        LNV_UI_EVENT_POINTER_CANCEL, LNV_UI_EVENT_DRAG_END,     LNV_UI_EVENT_POINTER_DOWN, LNV_UI_EVENT_POINTER_UP,
        LNV_UI_EVENT_POINTER_MOVE,   LNV_UI_EVENT_POINTER_ENTER, LNV_UI_EVENT_POINTER_LEAVE, LNV_UI_EVENT_FOCUS_GAINED,
        LNV_UI_EVENT_FOCUS_LOST,     LNV_UI_EVENT_CLICK,        LNV_UI_EVENT_DRAG_START,   LNV_UI_EVENT_DRAG_MOVE,
        LNV_UI_EVENT_VALUE_CHANGED,  LNV_UI_EVENT_POPUP_CLOSED,
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(types); ++i) { /* the first two always */
        if (i >= 2u && re_below_(w, 3u) != 0u) continue;
        LNV_CHECK_OK(lnv_node_on(w->ui, node, types[i], re_below_(w, 4u) == 0u ? LNV_HANDLER_HANDLED_TOO : 0u, re_heard_, w, NULL));
    }
}

static LnvResult re_create_item_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    const LnvResult r = lnv_node_create(ui, LNV_WIDGET_SLIDER, out_node);
    LNV_UNUSED(view_type);
    if (r == LNV_OK) {
        LNV_CHECK_OK(lnv_node_set_length(ui, *out_node, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
        re_listen_((RandomEvents_ *)user, *out_node);
    }
    return r;
}

static void re_bind_item_(LnvUi *ui, LnvNode node, const LnvListModel *model, uint32_t index, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(model);
    LNV_UNUSED(index);
    LNV_UNUSED(user);
}

/* A new control at `i`, in one of the others. Called in handlers as well: any of it can be refused. */
static void re_add_(RandomEvents_ *w, uint32_t i)
{
    static const LnvWidgetClassId classes[] = {
        LNV_WIDGET_ROW,         LNV_WIDGET_COLUMN, LNV_WIDGET_STACK,     LNV_WIDGET_PANEL,  LNV_WIDGET_SCROLL_VIEW, LNV_WIDGET_TAB_VIEW,
        LNV_WIDGET_LIST_VIEW,   LNV_WIDGET_SLIDER, LNV_WIDGET_SLIDER,    LNV_WIDGET_BUTTON, LNV_WIDGET_BUTTON,      LNV_WIDGET_SWITCH,
    };
    const uint32_t pick = re_below_(w, (uint32_t)LNV_ARRAY_COUNT(classes));
    const LnvNode parent = w->node[re_below_(w, RE_NODES)];
    LnvNode n = {0u};
    if (lnv_node_create(w->ui, classes[pick], &n) != LNV_OK) return;
    w->node[i] = n;
    re_listen_(w, n);
    if (pick >= 6u) {
        (void)lnv_node_set_length(w->ui, n, LNV_PROP_WIDTH, lnv_length_dp((float)(40u + re_below_(w, 100u))));
        (void)lnv_node_set_length(w->ui, n, LNV_PROP_HEIGHT, lnv_length_dp((float)(20u + re_below_(w, 60u))));
    }
    if (classes[pick] == LNV_WIDGET_LIST_VIEW) {
        LnvListViewDelegate d = lnv_list_view_delegate_default();
        d.create_item = re_create_item_;
        d.bind_item = re_bind_item_;
        d.user = w;
        (void)lnv_list_view_set_delegate(w->ui, n, &d);
        if (w->changed == NULL && lnv_list_view_set_model(w->ui, n, &w->model) == LNV_OK) w->list = n;
    }
    if (lnv_node_append(w->ui, parent, n) != LNV_OK && lnv_node_append(w->ui, lnv_ui_root(w->ui), n) != LNV_OK) {
        lnv_node_destroy(w->ui, n);
        w->node[i].id = 0u;
    }
}

static void re_popup_(RandomEvents_ *w)
{
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvNode button = {0u};
    if (w->popups >= 200u || lnv_node_create(w->ui, LNV_WIDGET_COLUMN, &pd.content) != LNV_OK) return;
    w->popups++;
    re_listen_(w, pd.content);
    if (lnv_node_create(w->ui, LNV_WIDGET_BUTTON, &button) == LNV_OK) {
        re_listen_(w, button);
        (void)lnv_node_set_length(w->ui, button, LNV_PROP_WIDTH, lnv_length_dp(60.0f));
        (void)lnv_node_append(w->ui, pd.content, button);
    }
    pd.anchor = w->node[re_below_(w, RE_NODES)];
    pd.flags = re_below_(w, 3u) == 0u ? LNV_POPUP_MODAL : LNV_POPUP_LIGHT_DISMISS;
    if (lnv_ui_open_popup(w->ui, &pd) != LNV_OK) {
        lnv_node_destroy(w->ui, pd.content);
    } else {
        const uint32_t i = 1u + re_below_(w, RE_NODES - 1u);
        if (!lnv_node_is_valid(w->ui, w->node[i])) w->node[i] = pd.content;
    }
}

static void re_disturb_(RandomEvents_ *w)
{
    const uint32_t i = 1u + re_below_(w, RE_NODES - 1u);
    const LnvNode n = w->node[i], other = w->node[re_below_(w, RE_NODES)];
    LnvListChange change;
    switch (re_below_(w, 12u)) {
    case 0u: lnv_node_destroy(w->ui, n); break;
    case 1u: (void)lnv_node_detach(w->ui, n); break;
    case 2u:
    case 3u: (void)lnv_node_append(w->ui, other, n); break;
    case 4u: (void)lnv_node_set_bool(w->ui, n, LNV_PROP_ENABLED, re_below_(w, 2u) != 0u); break;
    case 5u: (void)lnv_node_set_enum(w->ui, n, LNV_PROP_VISIBILITY, re_below_(w, 3u)); break;
    case 6u: re_popup_(w); break;
    case 7u: lnv_ui_close_popup(w->ui, n); break;
    case 8u:
        w->rows = re_below_(w, 60u);
        memset(&change, 0, sizeof(change));
        change.kind = LNV_LIST_CHANGE_RESET;
        if (w->changed != NULL) w->changed(w->changed_user, &change);
        break;
    case 9u: (void)lnv_node_capture_pointer(w->ui, n, 1u + re_below_(w, 3u)); break;
    case 10u: (void)lnv_ui_release_pointer(w->ui, 1u + re_below_(w, 3u)); break;
    default: (void)lnv_node_focus(w->ui, n, LNV_FOCUS_PROGRAM); break;
    }
}

static void re_frame_(RandomEvents_ *w, int64_t now)
{
    static const LnvEventType types[10] = {
        LNV_EVENT_POINTER_DOWN, LNV_EVENT_POINTER_DOWN, LNV_EVENT_POINTER_DOWN, LNV_EVENT_POINTER_MOVE, LNV_EVENT_POINTER_MOVE,
        LNV_EVENT_POINTER_MOVE, LNV_EVENT_POINTER_MOVE, LNV_EVENT_POINTER_UP,   LNV_EVENT_POINTER_UP,   LNV_EVENT_POINTER_CANCEL,
    };
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvValue v;
    uint32_t k;
    for (k = 1u + re_below_(w, 5u); k > 0u; --k) {
        const LnvEventType type = types[re_below_(w, 10u)];
        const uint64_t id = 1u + re_below_(w, 3u);
        const float x = (float)re_below_(w, 400u), y = (float)re_below_(w, 300u);
        const LnvEvent ev = make_ptr_ev(type, id, id == 1u ? LNV_POINTER_MOUSE : LNV_POINTER_TOUCH, LNV_BUTTON_LEFT, 1u, x, y, now);
        LNV_CHECK_OK(lnv_ui_push_event(w->ui, &ev));
    }
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = now;
    LNV_CHECK_OK(lnv_ui_begin_frame(w->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(w->ui));
    if (re_below_(w, 3u) == 0u) re_disturb_(w);
    if (re_below_(w, 4u) == 0u) { /* rows with a pointer on them go */
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_POINT;
        v.u.vec2 = lnv_vec2(0.0f, (float)re_below_(w, 600u));
        (void)lnv_node_set(w->ui, w->list, LNV_PROP_SCROLL_OFFSET, &v);
    }
    k = 1u + re_below_(w, RE_NODES - 1u);
    if (!lnv_node_is_valid(w->ui, w->node[k])) re_add_(w, k);
}

static void test_random_disturbance(void)
{
    uint32_t run, i, heard = 0u;
    for (run = 1u; run <= RE_RUNS; ++run) {
        LnvContext *ctx = NULL;
        RandomEvents_ w;
        memset(&w, 0, sizeof(w));
        w.model.vtbl = &g_re_model_;
        w.rows = 40u;
        w.rng = run * 2654435761u | 1u;
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &w.ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(w.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
        if ((run & 1u) != 0u) LNV_CHECK_OK(lnv_ui_enable_motion(w.ui));
        w.node[0] = lnv_ui_root(w.ui);
        for (i = 1u; i < RE_NODES; ++i) re_add_(&w, i);
        for (i = 1u; i <= RE_FRAMES; ++i) re_frame_(&w, (int64_t)i * 16 * LNV_NS_PER_MS);
        heard += w.heard;
        lnv_ui_destroy(w.ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
    LNV_CHECK(heard > RE_RUNS * 20u); /* else it tests nothing */
}

LNV_TEST_SUITE(ui_events) = {
    {"ui.events.random_disturbance", test_random_disturbance},
    {"ui.events.routing_handled_and_reentrancy", test_routing_handled_and_reentrancy},
    {"ui.events.property_changed_values_stay", test_property_changed_values_stay},
    {"ui.events.property_changed_joins_up", test_property_changed_joins_up},
    {"ui.events.property_changed_without_memory", test_property_changed_without_memory},
    {"ui.events.property_changed_many_handlers", test_property_changed_many_handlers},
    {"ui.events.hit_test_zindex_transform_clip_hover_cursor", test_hit_test_zindex_transform_clip_hover_cursor},
    {"ui.events.capture_gestures_and_wheel_scroll", test_capture_gestures_and_wheel_scroll},
    {"ui.events.wheel_distance", test_wheel_distance},
    {"ui.events.focus_tab_scope_arrow_ime_and_timers", test_focus_tab_scope_arrow_ime_and_timers},
    {"ui.events.timer_rerequested_when_due_waits_for_next_frame", test_timer_rerequested_when_due_waits_for_next_frame},
    {"ui.events.commands_shortcuts_queue_overflow_and_zero_alloc", test_commands_shortcuts_queue_overflow_and_zero_alloc},
    {"ui.events.hover_pressed_chains_and_detach", test_hover_pressed_chains_and_detach},
    {"ui.events.queue_string_and_critical_limits", test_queue_string_and_critical_limits},
    {"ui.events.not_for_the_interface", test_not_for_the_interface},
    {"ui.events.find_command_scopes_and_disabled", test_find_command_scopes_and_disabled},
    {"ui.events.nested_dispatch_stops_on_destroyed_node", test_nested_dispatch_stops_on_destroyed_node},
    {"ui.events.qa_deadline_near_int64_max", test_qa_deadline_near_int64_max},
    {"ui.events.mobile_safe_insets_and_ime_pan", test_mobile_safe_insets_and_ime_pan},
    {"ui.events.mobile_soft_keyboard_mirror", test_mobile_soft_keyboard_mirror},
    {"ui.events.mobile_replace_inside_a_letter", test_mobile_replace_inside_a_letter},
    {"ui.events.mobile_keyboard_kind", test_mobile_keyboard_kind},
    {"ui.events.mobile_text_from_the_application", test_mobile_text_from_the_application},
    {"ui.events.mobile_text_typed_after_another_one", test_mobile_text_typed_after_another_one},
    {"ui.events.mobile_part_of_a_long_text", test_mobile_part_of_a_long_text},
    {"ui.events.mobile_letter_as_the_part_moves", test_mobile_letter_as_the_part_moves},
    {"ui.events.mobile_more_than_a_part_at_once", test_mobile_more_than_a_part_at_once},
    {"ui.events.wheel_scroll_model_destroys_view", test_wheel_scroll_model_destroys_view},
    {"ui.events.command_disable_updates_open_menu", test_command_disable_updates_open_menu},
    {"ui.events.captured_control_disabled_or_hidden_cancels", test_captured_control_disabled_or_hidden_cancels},
    {"ui.events.hit_test_zorder_oom_fallback", test_hit_test_zorder_oom_fallback},
    {"ui.events.window_focus_lost_closes_light_dismiss_only", test_window_focus_lost_closes_light_dismiss_only},
    {"ui.events.hover_callback_detaches_or_moves_target", test_hover_callback_detaches_or_moves_target},
    {"ui.events.timer_reset_and_cancel_waits_for_next_frame", test_timer_reset_and_cancel_waits_for_next_frame},
    {"ui.events.ime_pan_pointer_position", test_ime_pan_pointer_position},
    {"ui.events.detached_or_reparented_control_cancels", test_detached_or_reparented_control_cancels},
    {"ui.events.start_drag_during_pointer_up_fails", test_start_drag_during_pointer_up_fails},
};
LNV_TEST_SUITE_COUNT(ui_events);
