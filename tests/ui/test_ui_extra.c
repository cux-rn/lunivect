/*
 * Lunivect UI - Data binding, popups/overlay, derived semantics, draw recording & custom chrome
 * hit-testing tests (T2-UI-01 PR 5/5, RFC-0011 §2, §9, §10, §11, §14, §15.2).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

#include <lunivect/ui.h>

#include <math.h>
#include <string.h>

/* ==== Shared Helpers ========================================================================= */

typedef struct P5AllocStats {
    uint64_t allocs;
    uint64_t reallocs;
    uint64_t frees;
    uint64_t live_bytes;
} P5AllocStats;

static void *p5_alloc(void *user, size_t size, size_t align)
{
    P5AllocStats *s = (P5AllocStats *)user;
    void *p = lnv_default_allocator()->alloc(NULL, size, align);
    if (p != NULL) {
        s->allocs++;
        s->live_bytes += size;
    }
    return p;
}

static void *p5_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    P5AllocStats *s = (P5AllocStats *)user;
    void *p = lnv_default_allocator()->realloc(NULL, ptr, old_size, new_size, align);
    if (p != NULL) {
        s->reallocs++;
        s->live_bytes = s->live_bytes - old_size + new_size;
    }
    return p;
}

static void p5_free(void *user, void *ptr, size_t size, size_t align)
{
    P5AllocStats *s = (P5AllocStats *)user;
    if (ptr != NULL) {
        s->frees++;
        s->live_bytes -= size;
    }
    lnv_default_allocator()->free(NULL, ptr, size, align);
}

static void p5_step(LnvUi *ui, float w, float h, int64_t time_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static LnvValue p5_val_f32(float f)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = f;
    return v;
}

static LnvValue p5_val_str(const char *s)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = s;
    v.u.str.len = strlen(s);
    return v;
}

static LnvEvent p5_ptr_ev(LnvEventType type, uint64_t pid, float x, float y, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = ts;
    ev.u.pointer.pointer_id = pid;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = (type == LNV_EVENT_POINTER_DOWN || type == LNV_EVENT_POINTER_UP) ? LNV_BUTTON_LEFT : LNV_BUTTON_NONE;
    ev.u.pointer.clicks = (type == LNV_EVENT_POINTER_DOWN || type == LNV_EVENT_POINTER_UP) ? 1u : 0u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    return ev;
}

static LnvEvent p5_key_ev(LnvKey key, LnvKeyMods mods, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    return ev;
}

/* ==== Suite 1: Data Binding & LnvStore (RFC-0011 §9) ========================================= */

typedef struct PrefixRec {
    uint32_t count;
    char last_path[64];
} PrefixRec;

static void prefix_cb(void *user, const char *path)
{
    PrefixRec *r = (PrefixRec *)user;
    size_t len = strlen(path);
    if (len >= sizeof(r->last_path)) len = sizeof(r->last_path) - 1u;
    memcpy(r->last_path, path, len);
    r->last_path[len] = '\0';
    r->count++;
}

static void test_store_paths_prefix_and_limits(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvStore *st = NULL;
    LnvModel *m = NULL;
    LnvValue v, out;
    PrefixRec rec;
    uint64_t tok = 0u;
    char long_path[300];

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    m = lnv_store_model(st);
    LNV_REQUIRE(m != NULL && m->vtbl != NULL);

    /* Invalid paths rejected. */
    v = p5_val_f32(1.0f);
    LNV_CHECK_EQ_INT(lnv_store_set(st, "", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_store_set(st, ".a", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_store_set(st, "a.", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_store_set(st, "a..b", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_store_set(st, "1abc", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_store_set(st, "a.b-c", &v), LNV_ERR_INVALID_ARGUMENT);

    /* > 16 segments or > 256 bytes -> LNV_ERR_LIMIT_EXCEEDED. */
    LNV_CHECK_EQ_INT(lnv_store_set(st, "a.b.c.d.e.f.g.h.i.j.k.l.m.n.o.p.q", &v), LNV_ERR_LIMIT_EXCEEDED);
    memset(long_path, 'x', 260u);
    long_path[260] = '\0';
    LNV_CHECK_EQ_INT(lnv_store_set(st, long_path, &v), LNV_ERR_LIMIT_EXCEEDED);

    /* Prefix subscription: subscribing to "user" receives "user" and "user.name", NOT "username"! */
    memset(&rec, 0, sizeof(rec));
    LNV_REQUIRE(m->vtbl->subscribe(m, "user", prefix_cb, &rec, &tok) == LNV_OK);

    {
        char stack_str[16];
        memcpy(stack_str, "Alice", 6u);
        v = p5_val_str(stack_str);
        LNV_CHECK_OK(lnv_store_set(st, "user.name", &v));
        memcpy(stack_str, "XXXXX", 6u); /* verify deep copy */
    }
    LNV_CHECK_EQ_U64(rec.count, 1u);
    LNV_CHECK(strcmp(rec.last_path, "user.name") == 0);
    LNV_CHECK_OK(lnv_store_get(st, "user.name", &out));
    LNV_CHECK_EQ_U64(out.type, LNV_VALUE_STRING);
    LNV_CHECK(strcmp(out.u.str.ptr, "Alice") == 0);

    v = p5_val_str("Bob");
    LNV_CHECK_OK(lnv_store_set(st, "username", &v));
    LNV_CHECK_EQ_U64(rec.count, 1u); /* must NOT match sibling prefix */

    m->vtbl->unsubscribe(m, tok);
    LNV_CHECK_OK(lnv_store_set(st, "user.name", &v));
    LNV_CHECK_EQ_U64(rec.count, 1u);

    lnv_store_destroy(st);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct CountingModel {
    LnvModel base;
    LnvStore *inner;
    uint32_t get_calls;
    uint32_t set_calls;
} CountingModel;

static LnvResult cm_get(LnvModel *m, const char *path, LnvValue *out_v)
{
    CountingModel *cm = (CountingModel *)m;
    cm->get_calls++;
    return lnv_store_get(cm->inner, path, out_v);
}

static LnvResult cm_set(LnvModel *m, const char *path, const LnvValue *v)
{
    CountingModel *cm = (CountingModel *)m;
    cm->set_calls++;
    return lnv_store_set(cm->inner, path, v);
}

static LnvResult cm_sub(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_tok)
{
    CountingModel *cm = (CountingModel *)m;
    LnvModel *im = lnv_store_model(cm->inner);
    return im->vtbl->subscribe(im, path, fn, user, out_tok);
}

static void cm_unsub(LnvModel *m, uint64_t tok)
{
    CountingModel *cm = (CountingModel *)m;
    LnvModel *im = lnv_store_model(cm->inner);
    im->vtbl->unsubscribe(im, tok);
}

static const LnvModelVtbl g_cm_vtbl = {
    (uint32_t)sizeof(LnvModelVtbl), cm_get, cm_set, cm_sub, cm_unsub
};

static LnvResult half_scale_convert(void *user, const LnvValue *in, LnvValue *out, bool to_model)
{
    bool *fail_flag = (bool *)user;
    if (fail_flag != NULL && *fail_flag) return LNV_ERR_PARSE;
    if (in->type != LNV_VALUE_FLOAT) return LNV_ERR_INVALID_ARGUMENT;
    memset(out, 0, sizeof(*out));
    out->type = LNV_VALUE_FLOAT;
    out->u.f = to_model ? (in->u.f * 2.0f) : (in->u.f * 0.5f);
    return LNV_OK;
}

static void test_binding_batching_two_way_converter_and_clear(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    CountingModel cm;
    LnvWidgetClassId box_cls = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root, n1, n2, n3;
    LnvBindingDesc bd;
    LnvSubscription sub1 = {0u}, sub2 = {0u};
    LnvValue v;
    bool fail_conv = false;
    int i;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);

    memset(&cm, 0, sizeof(cm));
    cm.base.vtbl = &g_cm_vtbl;
    cm.inner = st;

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "BindBox";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &box_cls) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, box_cls, &n1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, box_cls, &n2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, box_cls, &n3) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, n1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, n2) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, n3) == LNV_OK);

    v = p5_val_f32(0.4f);
    LNV_CHECK_OK(lnv_store_set(st, "alpha", &v));
    v = p5_val_f32(0.8f);
    LNV_CHECK_OK(lnv_store_set(st, "scaled", &v));

    /* 1. ONE_WAY binding pulls initial value immediately; 10 writes batch into 1 pull on update! */
    bd = lnv_binding_desc_default();
    bd.model = &cm.base;
    bd.path = "alpha";
    bd.mode = LNV_BINDING_ONE_WAY;
    LNV_CHECK_OK(lnv_node_bind(ui, n1, LNV_PROP_OPACITY, &bd, &sub1));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, n1, LNV_PROP_OPACITY), 0.4f, 1e-5f);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, n1, LNV_PROP_OPACITY), LNV_SOURCE_BINDING);

    /* ONE_TIME pulls once and ignores subsequent updates. */
    bd.mode = LNV_BINDING_ONE_TIME;
    LNV_CHECK_OK(lnv_node_bind(ui, n3, LNV_PROP_OPACITY, &bd, NULL));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, n3, LNV_PROP_OPACITY), 0.4f, 1e-5f);

    cm.get_calls = 0u;
    for (i = 1; i <= 10; ++i) {
        v = p5_val_f32((float)i * 0.09f);
        LNV_CHECK_OK(lnv_store_set(st, "alpha", &v));
    }
    /* Not applied synchronously before update! */
    LNV_CHECK_NEAR(lnv_node_get_float(ui, n1, LNV_PROP_OPACITY), 0.4f, 1e-5f);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));

    p5_step(ui, 800.0f, 600.0f, 10 * LNV_NS_PER_MS);
    /* Exactly ONE pull for all 10 writes! */
    LNV_CHECK_EQ_U64(cm.get_calls, 1u);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, n1, LNV_PROP_OPACITY), 0.9f, 1e-5f);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, n3, LNV_PROP_OPACITY), 0.4f, 1e-5f); /* ONE_TIME unchanged */

    /* 2. TWO_WAY binding with converter + echo suppression + converter failure resilience! */
    bd = lnv_binding_desc_default();
    bd.model = &cm.base;
    bd.path = "scaled";
    bd.mode = LNV_BINDING_TWO_WAY;
    bd.convert = half_scale_convert;
    bd.user = &fail_conv;
    LNV_CHECK_OK(lnv_node_bind(ui, n2, LNV_PROP_OPACITY, &bd, &sub2));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, n2, LNV_PROP_OPACITY), 0.4f, 1e-5f); /* 0.8 * 0.5 */

    cm.get_calls = 0u;
    cm.set_calls = 0u;
    LNV_CHECK_OK(lnv_node_set_float(ui, n2, LNV_PROP_OPACITY, 0.35f));
    LNV_CHECK_EQ_U64(cm.set_calls, 1u);
    LNV_CHECK_OK(lnv_store_get(st, "scaled", &v));
    LNV_CHECK_NEAR(v.u.f, 0.7f, 1e-5f); /* 0.35 * 2.0 */
    /* Echo from store_set MUST have been suppressed: update must perform 0 pulls! */
    p5_step(ui, 800.0f, 600.0f, 20 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(cm.get_calls, 0u);

    /* Converter failure logs warning, skips update, keeps binding alive! */
    fail_conv = true;
    v = p5_val_f32(0.2f);
    LNV_CHECK_OK(lnv_store_set(st, "scaled", &v));
    p5_step(ui, 800.0f, 600.0f, 30 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, n2, LNV_PROP_OPACITY), 0.35f, 1e-5f); /* unchanged */

    fail_conv = false;
    v = p5_val_f32(0.5f);
    LNV_CHECK_OK(lnv_store_set(st, "scaled", &v));
    p5_step(ui, 800.0f, 600.0f, 40 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, n2, LNV_PROP_OPACITY), 0.25f, 1e-5f); /* alive! */

    /* 3. lnv_node_clear cancels binding; lnv_ui_unsubscribe cancels binding. */
    LNV_CHECK_OK(lnv_node_clear(ui, n2, LNV_PROP_OPACITY));
    v = p5_val_f32(1.0f);
    LNV_CHECK_OK(lnv_store_set(st, "scaled", &v));
    p5_step(ui, 800.0f, 600.0f, 50 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, n2, LNV_PROP_OPACITY), 1.0f, 1e-5f); /* default opacity 1.0 */
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, n2, LNV_PROP_OPACITY), LNV_SOURCE_DEFAULT);

    lnv_ui_unsubscribe(ui, sub1);
    v = p5_val_f32(0.1f);
    LNV_CHECK_OK(lnv_store_set(st, "alpha", &v));
    p5_step(ui, 800.0f, 600.0f, 60 * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, n1, LNV_PROP_OPACITY), 0.9f, 1e-5f); /* unsubscribed */
    LNV_UNUSED(sub2);

    lnv_ui_destroy(ui);
    lnv_store_destroy(st);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Suite 2: Popups / Same-Surface Overlay (RFC-0011 §10) ================================== */

typedef struct PopupCloseLog {
    uint32_t count;
    LnvPopupCloseReason last_reason;
} PopupCloseLog;

static void popup_closed_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    PopupCloseLog *pl = (PopupCloseLog *)user;
    const LnvPopupClosedEventArgs *a = (const LnvPopupClosedEventArgs *)ev->args;
    LNV_UNUSED(ui);
    LNV_REQUIRE(a != NULL);
    pl->count++;
    pl->last_reason = a->reason;
}

static void test_popup_placement_flip_clamp_modal_and_dismiss(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId btn_cls = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root, abs_p, anchor_bot, bg_btn, pop, pop_b1, pop_b2;
    LnvPopupDesc pd;
    PopupCloseLog pcl;
    LnvEvent ev;
    LnvRect pb;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "PopBtn";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    wd.focusable = true;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &btn_cls) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &abs_p) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_cls, &anchor_bot) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_cls, &bg_btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, abs_p) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, abs_p, anchor_bot) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, abs_p, bg_btn) == LNV_OK);

    /* Place anchor near bottom (y=550, h=30) in 800x600 viewport -> 100dp BELOW popup MUST flip ABOVE (y=450)! */
    LNV_CHECK_OK(lnv_node_set_length(ui, anchor_bot, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(720.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, anchor_bot, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(550.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, anchor_bot, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, anchor_bot, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));

    LNV_CHECK_OK(lnv_node_set_length(ui, bg_btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, bg_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));

    /* Detached popup with 2 focusable buttons inside a Column (160x100). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &pop) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_cls, &pop_b1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_cls, &pop_b2) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, pop, pop_b1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, pop, pop_b2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, pop, LNV_PROP_WIDTH, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pop, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pop_b1, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pop_b2, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));

    memset(&pcl, 0, sizeof(pcl));
    LNV_CHECK_OK(lnv_node_on(ui, pop, LNV_UI_EVENT_POPUP_CLOSED, 0u, popup_closed_cb, &pcl, NULL));

    p5_step(ui, 800.0f, 600.0f, 10 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_focus(ui, bg_btn, LNV_FOCUS_PROGRAM));

    /* Opening an already-attached node is rejected with PRECONDITION. */
    pd = lnv_popup_desc_default();
    pd.content = bg_btn;
    LNV_CHECK_EQ_INT(lnv_ui_open_popup(ui, &pd), LNV_ERR_PRECONDITION);

    /* Open BELOW anchor_bot -> flips ABOVE (y=450) and clamps X (720+160 > 800 -> x=640)! */
    pd = lnv_popup_desc_default();
    pd.content = pop;
    pd.anchor = anchor_bot;
    pd.placement = LNV_POPUP_BELOW;
    pd.flags = LNV_POPUP_MODAL | LNV_POPUP_LIGHT_DISMISS;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    /* Cannot attach an open popup root into the normal tree. */
    LNV_CHECK_EQ_INT(lnv_node_append(ui, root, pop), LNV_ERR_PRECONDITION);

    p5_step(ui, 800.0f, 600.0f, 20 * LNV_NS_PER_MS);
    pb = lnv_node_bounds(ui, pop);
    LNV_CHECK_NEAR(pb.x, 640.0f, 1e-3f);
    LNV_CHECK_NEAR(pb.y, 450.0f, 1e-3f);

    /* MODAL blocks hit-test on bg_btn (50, 20) and traps Tab between pop_b1 and pop_b2! */
    LNV_CHECK_EQ_U64(lnv_ui_hit_test(ui, lnv_vec2(50.0f, 20.0f)).id, 0u);
    LNV_CHECK(lnv_node_eq(lnv_ui_hit_test(ui, lnv_vec2(660.0f, 460.0f)), pop_b1));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), pop_b1));
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), pop_b2));
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), pop_b1)); /* wrapped inside modal scope! */

    /* Escape closes LIGHT_DISMISS popup with LNV_POPUP_CLOSE_ESCAPE, restores focus to bg_btn, detaches pop! */
    ev = p5_key_ev(LNV_KEY_ESCAPE, 0u, 30 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    p5_step(ui, 800.0f, 600.0f, 30 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(pcl.count, 1u);
    LNV_CHECK_EQ_U64(pcl.last_reason, LNV_POPUP_CLOSE_ESCAPE);
    LNV_CHECK(lnv_node_is_valid(ui, pop));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), bg_btn));

    /* Re-open CENTER with LIGHT_DISMISS and dismiss via outside click -> LNV_POPUP_CLOSE_OUTSIDE! */
    pd = lnv_popup_desc_default();
    pd.content = pop;
    pd.placement = LNV_POPUP_CENTER;
    pd.flags = LNV_POPUP_LIGHT_DISMISS;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    p5_step(ui, 800.0f, 600.0f, 40 * LNV_NS_PER_MS);
    pb = lnv_node_bounds(ui, pop);
    LNV_CHECK_NEAR(pb.x, 320.0f, 1e-3f);
    LNV_CHECK_NEAR(pb.y, 250.0f, 1e-3f);

    ev = p5_ptr_ev(LNV_EVENT_POINTER_DOWN, 1u, 10.0f, 10.0f, 50 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    p5_step(ui, 800.0f, 600.0f, 50 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(pcl.count, 2u);
    LNV_CHECK_EQ_U64(pcl.last_reason, LNV_POPUP_CLOSE_OUTSIDE);

    /* Re-open POINTER at last pointer position (10, 10) and close programmatically -> LNV_POPUP_CLOSE_PROGRAM! */
    pd = lnv_popup_desc_default();
    pd.content = pop;
    pd.placement = LNV_POPUP_POINTER;
    pd.offset = lnv_vec2(5.0f, 5.0f);
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    p5_step(ui, 800.0f, 600.0f, 60 * LNV_NS_PER_MS);
    pb = lnv_node_bounds(ui, pop);
    LNV_CHECK_NEAR(pb.x, 15.0f, 1e-3f);
    LNV_CHECK_NEAR(pb.y, 15.0f, 1e-3f);

    lnv_ui_close_popup(ui, pop);
    LNV_CHECK_EQ_U64(pcl.count, 3u);
    LNV_CHECK_EQ_U64(pcl.last_reason, LNV_POPUP_CLOSE_PROGRAM);

    /* Re-open modal popup and destroy its content directly -> fires POPUP_CLOSED and restores focus (#88 follow-up #7)! */
    LNV_CHECK_OK(lnv_node_focus(ui, bg_btn, LNV_FOCUS_PROGRAM));
    pd = lnv_popup_desc_default();
    pd.content = pop;
    pd.placement = LNV_POPUP_CENTER;
    pd.flags = LNV_POPUP_MODAL;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
    p5_step(ui, 800.0f, 600.0f, 70 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), pop_b1));
    lnv_node_destroy(ui, pop);
    LNV_CHECK_EQ_U64(pcl.count, 4u);
    LNV_CHECK_EQ_U64(pcl.last_reason, LNV_POPUP_CLOSE_PROGRAM);
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), bg_btn));
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct PopupFontLog {
    uint32_t font_hits;
    float old_size;
    float new_size;
} PopupFontLog;

static void popup_font_changed_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    PopupFontLog *pl = (PopupFontLog *)user;
    LNV_UNUSED(ui);
    LNV_REQUIRE(a != NULL);
    if (a->property == LNV_PROP_FONT_SIZE) {
        pl->font_hits++;
        pl->old_size = a->old_value.u.f;
        pl->new_size = a->new_value.u.f;
    }
}

static void test_popup_inheritance_theme_rtl_and_dynamic_update(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvTheme *dark = NULL;
    LnvWidgetClassId item_cls = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root, abs_p, dark_sub, anchor, pop1, pop1_child, pop2, pop2_child;
    LnvPopupDesc pd;
    LnvRect pb;
    LnvValue v, bg_light, bg_dark;
    PopupFontLog fl;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);

    /* Custom theme with a distinctive PopItem background color to verify dark-subtree inheritance. */
    {
        LnvThemeDesc td = lnv_theme_desc_default();
        LnvStyleSetter setters[1];
        LnvStyleRule rules[1];
        memset(setters, 0, sizeof(setters));
        setters[0].property = "background";
        setters[0].value.type = LNV_VALUE_BRUSH;
        setters[0].value.u.brush = lnv_paint_solid(lnv_color8(12u, 34u, 56u, 255u));
        memset(rules, 0, sizeof(rules));
        rules[0].widget = "PopItem";
        rules[0].setters = setters;
        rules[0].setter_count = 1u;
        td.rules = rules;
        td.rule_count = 1u;
        LNV_REQUIRE(lnv_theme_create(ctx, &td, &dark) == LNV_OK);
    }

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "PopItem";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &item_cls) == LNV_OK);

    root = lnv_ui_root(ui);
    /* 1. Root has direction=rtl (2) and fontSize=18. */
    LNV_CHECK_OK(lnv_node_set_enum(ui, root, LNV_PROP_DIRECTION, 2u));
    LNV_CHECK_OK(lnv_node_set_float(ui, root, LNV_PROP_FONT_SIZE, 18.0f));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &abs_p) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &dark_sub) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, item_cls, &anchor) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, abs_p) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, abs_p, dark_sub) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, dark_sub, anchor) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set_theme(ui, dark_sub, dark));
    LNV_CHECK_OK(lnv_node_set_length(ui, dark_sub, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, dark_sub, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, dark_sub, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, dark_sub, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, anchor, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, anchor, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));

    /* Popup 1: anchorless (inherits from root: rtl + fontSize=18 + default theme). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &pop1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, item_cls, &pop1_child) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, pop1, pop1_child) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, pop1, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pop1, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));

    /* Popup 2: anchored inside dark_sub (inherits dark theme + RTL placement mirroring). */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &pop2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, item_cls, &pop2_child) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, pop2, pop2_child) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, pop2, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pop2, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));

    p5_step(ui, 800.0f, 600.0f, 10 * LNV_NS_PER_MS);

    pd = lnv_popup_desc_default();
    pd.content = pop1;
    pd.placement = LNV_POPUP_CENTER;
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));

    pd = lnv_popup_desc_default();
    pd.content = pop2;
    pd.anchor = anchor;
    pd.placement = LNV_POPUP_END; /* In RTL, END mirrors to START (left of anchor at x=300 -> x=200)! */
    LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));

    p5_step(ui, 800.0f, 600.0f, 20 * LNV_NS_PER_MS);

    /* (a) Popup 1 child inherits direction=rtl (2) and fontSize=18 from root. */
    LNV_CHECK_OK(lnv_node_get(ui, pop1, LNV_PROP_DIRECTION, &v));
    LNV_CHECK_EQ_U64(v.u.bits, 2u);
    LNV_CHECK_OK(lnv_node_get(ui, pop1_child, LNV_PROP_DIRECTION, &v));
    LNV_CHECK_EQ_U64(v.u.bits, 2u);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, pop1, LNV_PROP_FONT_SIZE), 18.0f, 1e-5f);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, pop1_child, LNV_PROP_FONT_SIZE), 18.0f, 1e-5f);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, pop1_child, LNV_PROP_FONT_SIZE), LNV_SOURCE_INHERITED);

    /* (b) Popup 2 anchored in dark_sub inherits dark theme style AND RTL END -> left of anchor (x=200). */
    LNV_CHECK_OK(lnv_node_get(ui, pop1_child, LNV_PROP_BACKGROUND, &bg_light));
    LNV_CHECK_OK(lnv_node_get(ui, pop2_child, LNV_PROP_BACKGROUND, &bg_dark));
    LNV_CHECK_EQ_U64(bg_dark.type, LNV_VALUE_BRUSH);
    LNV_CHECK_EQ_U64(bg_dark.u.brush.kind, LNV_PAINT_SOLID);
    LNV_CHECK_EQ_U64(bg_dark.u.brush.color.r, 12u);
    LNV_CHECK_EQ_U64(bg_dark.u.brush.color.g, 34u);
    LNV_CHECK_EQ_U64(bg_dark.u.brush.color.b, 56u);
    LNV_CHECK(bg_light.u.brush.kind != LNV_PAINT_SOLID || bg_light.u.brush.color.r != 12u);
    pb = lnv_node_bounds(ui, pop2);
    LNV_CHECK_NEAR(pb.x, 200.0f, 1e-3f);
    LNV_CHECK_NEAR(pb.y, 100.0f, 1e-3f);

    /* (c) Changing root fontSize while popups are already open updates both popups on next lnv_ui_update! */
    memset(&fl, 0, sizeof(fl));
    LNV_CHECK_OK(lnv_node_on(ui, pop1_child, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, popup_font_changed_cb, &fl, NULL));
    LNV_CHECK_OK(lnv_node_set_float(ui, root, LNV_PROP_FONT_SIZE, 24.0f));
    p5_step(ui, 800.0f, 600.0f, 30 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(fl.font_hits, 1u);
    LNV_CHECK_NEAR(fl.old_size, 18.0f, 1e-5f);
    LNV_CHECK_NEAR(fl.new_size, 24.0f, 1e-5f);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, pop2_child, LNV_PROP_FONT_SIZE), 24.0f, 1e-5f);

    /* Destroying anchor falls back to root theme on next update. */
    lnv_node_destroy(ui, anchor);
    p5_step(ui, 800.0f, 600.0f, 40 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_get(ui, pop2_child, LNV_PROP_BACKGROUND, &bg_dark));
    LNV_CHECK(bg_dark.u.brush.kind != LNV_PAINT_SOLID || bg_dark.u.brush.color.r != 12u);

    lnv_ui_close_popup(ui, pop2);
    lnv_ui_close_popup(ui, pop1);
    lnv_node_destroy(ui, pop2);
    lnv_node_destroy(ui, pop1);
    lnv_theme_release(dark);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Suite 3: Derived Semantics Tree & Actions (RFC-0011 §11) =============================== */

static void sem_cmd_cb(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    (*(uint32_t *)user)++;
}

static void sem_click_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    (*(uint32_t *)user)++;
}

static void sem_val_changed_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    LNV_UNUSED(ui);
    LNV_REQUIRE(a != NULL);
    *(float *)user = a->new_value.u.f;
}

static void test_semantics_derivation_hoisting_and_actions(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId btn_cls = 0u, slider_cls = 0u;
    LnvWidgetClassDesc wd;
    LnvPropertyDesc btn_props[2];
    LnvPropertyDesc sld_props[4];
    LnvNode root, row, col, btn, sld, hidden_btn;
    LnvNode sem_kids[8];
    uint32_t n_kids;
    LnvSemantics sem;
    uint32_t click_cnt = 0u;
    float last_val = -1.0f;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);

    memset(btn_props, 0, sizeof(btn_props));
    btn_props[0].name = "text";
    btn_props[0].type = LNV_VALUE_STRING;
    btn_props[0].default_value = p5_val_str("");
    btn_props[0].flags = LNV_PROP_AFFECTS_RENDER | LNV_PROP_AFFECTS_SEMANTICS;
    btn_props[1].name = "command";
    btn_props[1].type = LNV_VALUE_COMMAND;
    btn_props[1].default_value.type = LNV_VALUE_COMMAND;
    btn_props[1].flags = LNV_PROP_AFFECTS_RENDER;

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "SemButton";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    wd.focusable = true;
    wd.semantic_role = LNV_ROLE_BUTTON;
    wd.properties = btn_props;
    wd.property_count = 2u;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &btn_cls) == LNV_OK);

    memset(sld_props, 0, sizeof(sld_props));
    sld_props[0].name = "value";
    sld_props[0].type = LNV_VALUE_FLOAT;
    sld_props[0].default_value = p5_val_f32(50.0f);
    sld_props[0].min_value = -INFINITY;
    sld_props[0].max_value = INFINITY;
    sld_props[1].name = "min";
    sld_props[1].type = LNV_VALUE_FLOAT;
    sld_props[1].default_value = p5_val_f32(0.0f);
    sld_props[1].min_value = -INFINITY;
    sld_props[1].max_value = INFINITY;
    sld_props[2].name = "max";
    sld_props[2].type = LNV_VALUE_FLOAT;
    sld_props[2].default_value = p5_val_f32(100.0f);
    sld_props[2].min_value = -INFINITY;
    sld_props[2].max_value = INFINITY;
    sld_props[3].name = "step";
    sld_props[3].type = LNV_VALUE_FLOAT;
    sld_props[3].default_value = p5_val_f32(10.0f);
    sld_props[3].min_value = -INFINITY;
    sld_props[3].max_value = INFINITY;

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "SemSlider";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    wd.focusable = true;
    wd.semantic_role = LNV_ROLE_SLIDER;
    wd.properties = sld_props;
    wd.property_count = 4u;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &slider_cls) == LNV_OK);

    /* Root -> Row (unnamed generic) -> Column (unnamed generic) -> [btn, sld, hidden_btn] */
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_cls, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, slider_cls, &sld) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_cls, &hidden_btn) == LNV_OK);

    LNV_REQUIRE(lnv_node_append(ui, root, row) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, row, col) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, col, btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, col, sld) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, col, hidden_btn) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_TEXT, "Submit"));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, hidden_btn, LNV_PROP_VISIBILITY, 1u)); /* hidden */

    p5_step(ui, 800.0f, 600.0f, 10 * LNV_NS_PER_MS);

    /* Unnamed Row/Column are hoisted; hidden_btn is skipped -> root's semantic children are [btn, sld]! */
    n_kids = lnv_ui_semantic_children(ui, root, sem_kids, 8u);
    LNV_CHECK_EQ_U64(n_kids, 2u);
    LNV_CHECK(lnv_node_eq(sem_kids[0], btn));
    LNV_CHECK(lnv_node_eq(sem_kids[1], sld));

    /* Button semantics derive name from `text`; `accessibleName` overrides it! */
    LNV_CHECK_OK(lnv_ui_semantics(ui, btn, &sem));
    LNV_CHECK_EQ_U64(sem.role, LNV_ROLE_BUTTON);
    LNV_CHECK(sem.name != NULL && strcmp(sem.name, "Submit") == 0);
    LNV_CHECK((sem.actions & (LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_FOCUS)) ==
              (LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_FOCUS));

    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_ACCESSIBLE_NAME, "Send Form"));
    LNV_CHECK_OK(lnv_ui_semantics(ui, btn, &sem));
    LNV_CHECK(sem.name != NULL && strcmp(sem.name, "Send Form") == 0);

    /* Naming `col` stops it from being hoisted! */
    LNV_CHECK_OK(lnv_node_set_string(ui, col, LNV_PROP_ACCESSIBLE_NAME, "Actions"));
    n_kids = lnv_ui_semantic_children(ui, root, sem_kids, 8u);
    LNV_CHECK_EQ_U64(n_kids, 1u);
    LNV_CHECK(lnv_node_eq(sem_kids[0], col));

    /* Semantic actions: CLICK on button, FOCUS, INCREMENT/DECREMENT/SET_VALUE on slider. */
    LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_CLICK, 0u, sem_click_cb, &click_cnt, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, sld, LNV_UI_EVENT_VALUE_CHANGED, 0u, sem_val_changed_cb, &last_val, NULL));

    LNV_CHECK_OK(lnv_ui_semantic_action(ui, btn, LNV_SEM_ACTION_CLICK, NULL));
    LNV_CHECK_EQ_U64(click_cnt, 1u);
    LNV_CHECK_OK(lnv_ui_semantic_action(ui, btn, LNV_SEM_ACTION_FOCUS, NULL));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), btn));

    LNV_CHECK_OK(lnv_ui_semantic_action(ui, sld, LNV_SEM_ACTION_INCREMENT, NULL));
    LNV_CHECK_NEAR(last_val, 60.0f, 1e-4f);
    LNV_CHECK_OK(lnv_ui_semantic_action(ui, sld, LNV_SEM_ACTION_DECREMENT, NULL));
    LNV_CHECK_NEAR(last_val, 50.0f, 1e-4f);
    {
        LnvValue sv = p5_val_f32(85.0f);
        LNV_CHECK_OK(lnv_ui_semantic_action(ui, sld, LNV_SEM_ACTION_SET_VALUE, &sv));
        LNV_CHECK_NEAR(last_val, 85.0f, 1e-4f);
        LNV_CHECK_OK(lnv_ui_semantics(ui, sld, &sem));
        LNV_CHECK_NEAR(sem.value, 85.0f, 1e-4f);
    }

    /* Action not in sem.actions (e.g. CLICK on a plain Row) returns LNV_ERR_UNSUPPORTED (#88 follow-up #5)! */
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action(ui, row, LNV_SEM_ACTION_CLICK, NULL), LNV_ERR_UNSUPPORTED);

    /* Unhandled CLICK executes bound LNV_PROP_COMMAND for BOTH pointer clicks and semantic clicks (#88 follow-up #6)! */
    {
        uint32_t cmd_hits = 0u;
        LnvCommand cmd = {0u};
        LnvCommandDesc cdsc;
        LnvValue cv;
        LnvEvent pev;
        LnvRect bb;
        memset(&cdsc, 0, sizeof(cdsc));
        cdsc.size = (uint32_t)sizeof(cdsc);
        cdsc.name = "form.submit";
        cdsc.execute = sem_cmd_cb;
        cdsc.user = &cmd_hits;
        LNV_REQUIRE(lnv_ui_command_create(ui, &cdsc, &cmd) == LNV_OK);
        memset(&cv, 0, sizeof(cv));
        cv.type = LNV_VALUE_COMMAND;
        cv.u.command = cmd;
        LNV_CHECK_OK(lnv_node_set(ui, btn, LNV_PROP_COMMAND, &cv));
        /* Semantic click executes command */
        LNV_CHECK_OK(lnv_ui_semantic_action(ui, btn, LNV_SEM_ACTION_CLICK, NULL));
        LNV_CHECK_EQ_U64(cmd_hits, 1u);
        /* Real pointer click executes command via the same shared CLICK path */
        bb = lnv_node_window_bounds(ui, btn);
        pev = p5_ptr_ev(LNV_EVENT_POINTER_DOWN, 1u, bb.x + 10.0f, bb.y + 10.0f, 15 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &pev));
        pev = p5_ptr_ev(LNV_EVENT_POINTER_UP, 1u, bb.x + 10.0f, bb.y + 10.0f, 16 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &pev));
        p5_step(ui, 800.0f, 600.0f, 16 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(cmd_hits, 2u);
        lnv_ui_command_destroy(ui, cmd);
    }

    /* Disabled button rejects semantic actions with LNV_ERR_PRECONDITION. */
    LNV_CHECK_OK(lnv_node_set_bool(ui, btn, LNV_PROP_ENABLED, false));
    p5_step(ui, 800.0f, 600.0f, 20 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action(ui, btn, LNV_SEM_ACTION_CLICK, NULL), LNV_ERR_PRECONDITION);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Suite 4: Draw Pipeline, Window Chrome Hit-Test & #84/#86 Follow-Ups ==================== */

typedef struct InhPropRec {
    uint32_t fg_hits;
    uint8_t old_r;
    uint8_t new_r;
} InhPropRec;

static void inh_prop_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    InhPropRec *r = (InhPropRec *)user;
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    LNV_UNUSED(ui);
    if (a != NULL && a->property == LNV_PROP_FOREGROUND) {
        r->fg_hits++;
        r->old_r = a->old_value.u.color.r;
        r->new_r = a->new_value.u.color.r;
    }
}

typedef struct DrawProbeState {
    uint32_t tag;
    uint32_t *order;
    uint32_t *count;
    LnvResult mutate_res;
} DrawProbeState;

static void probe_draw_cb(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    DrawProbeState *ps = (DrawProbeState *)lnv_node_user(self->ui, self->node);
    LnvPaint p = lnv_paint_solid(lnv_color8(40u, 80u, 120u, 255u));
    lnv_canvas_fill_rect(canvas, bounds, &p);
    /* Mutating inside draw MUST fail with LNV_ERR_PRECONDITION (RFC-0011 §6)! */
    if (ps != NULL) {
        ps->mutate_res = lnv_node_set_float(self->ui, self->node, LNV_PROP_OPACITY, 0.5f);
        if (ps->order != NULL && ps->count != NULL && *ps->count < 8u) {
            ps->order[(*ps->count)++] = ps->tag;
        }
    }
}

static void test_window_chrome_inherited_prop_and_draw(void)
{
    P5AllocStats cas;
    LnvAllocator ca;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId box_cls = 0u, probe_cls = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root, titlebar, search, close_btn, label, sub_host, sub_btn;
    LnvTheme *dark = NULL;
    InhPropRec inh_rec;
    LnvEvent ev;
    uint32_t i;

    memset(&cas, 0, sizeof(cas));
    memset(&ca, 0, sizeof(ca));
    ca.alloc = p5_alloc;
    ca.realloc = p5_realloc;
    ca.free = p5_free;
    ca.user = &cas;
    cd.allocator = &ca;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);

    /* 1. Headless lnv_ui_draw returns LNV_ERR_PRECONDITION (RFC-0011 §2). */
    LNV_CHECK_EQ_INT(lnv_ui_draw(ui, (LnvCanvas *)(uintptr_t)0x1), LNV_ERR_PRECONDITION);

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "ChromeBox";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &box_cls) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &titlebar) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, box_cls, &label) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, box_cls, &search) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, box_cls, &close_btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, titlebar) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, titlebar, label) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, titlebar, search) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, titlebar, close_btn) == LNV_OK);

    /* Titlebar Row (800x40, caption):
     * - label (0..100): normal hit-testable non-focusable title Text (windowChrome=none) -> walks up to CAPTION!
     * - search (100..300): focusable search input (windowChrome=none) -> stops walk at CLIENT!
     * - close_btn (300..340): focusable Close button with windowChrome=close -> returns CLOSE (chrome before focusable)! */
    LNV_CHECK_OK(lnv_node_set_length(ui, titlebar, LNV_PROP_WIDTH, lnv_length_dp(800.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, titlebar, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, titlebar, LNV_PROP_WINDOW_CHROME, LNV_WINDOW_HIT_CAPTION));

    LNV_CHECK_OK(lnv_node_set_length(ui, label, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, label, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));

    LNV_CHECK_OK(lnv_node_set_length(ui, search, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, search, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(ui, search, LNV_PROP_FOCUSABLE, true));

    LNV_CHECK_OK(lnv_node_set_length(ui, close_btn, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, close_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(ui, close_btn, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_set_enum(ui, close_btn, LNV_PROP_WINDOW_CHROME, LNV_WINDOW_HIT_CLOSE));

    /* 2. Subtree-themed branch (#84 follow-up) placed below titlebar & inherited PROPERTY_CHANGED (#86 follow-up). */
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, NULL, &dark) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &sub_host) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, box_cls, &sub_btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, sub_host) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, sub_host, sub_btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_theme(ui, sub_host, dark));
    LNV_CHECK_OK(lnv_node_set_length(ui, sub_host, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sub_host, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    {
        LnvValue mv;
        memset(&mv, 0, sizeof(mv));
        mv.type = LNV_VALUE_THICKNESS;
        mv.u.thickness = lnv_thickness(0.0f, 100.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(ui, sub_host, LNV_PROP_MARGIN, &mv));
    }
    LNV_CHECK_OK(lnv_node_set_length(ui, sub_btn, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sub_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_color(ui, root, LNV_PROP_FOREGROUND, lnv_color8(10u, 20u, 30u, 255u)));

    p5_step(ui, 800.0f, 600.0f, 10 * LNV_NS_PER_MS);

    /* Custom window chrome hit-testing (RFC-0011 §15.2, zero allocations!). */
    {
        uint64_t ha0 = cas.allocs;
        uint64_t hr0 = cas.reallocs;
        LNV_CHECK_EQ_U64(lnv_ui_window_hit_test(ui, lnv_vec2(50.0f, 20.0f)), LNV_WINDOW_HIT_CAPTION); /* hit-testable label -> walks up to caption Row */
        LNV_CHECK_EQ_U64(lnv_ui_window_hit_test(ui, lnv_vec2(200.0f, 15.0f)), LNV_WINDOW_HIT_CLIENT); /* focusable search box -> CLIENT */
        LNV_CHECK_EQ_U64(lnv_ui_window_hit_test(ui, lnv_vec2(320.0f, 20.0f)), LNV_WINDOW_HIT_CLOSE);  /* focusable close button -> CLOSE */
        LNV_CHECK_EQ_U64(lnv_ui_window_hit_test(ui, lnv_vec2(500.0f, 20.0f)), LNV_WINDOW_HIT_CAPTION);/* bare titlebar area -> CAPTION */
        LNV_CHECK_EQ_U64(lnv_ui_window_hit_test(ui, lnv_vec2(400.0f, 300.0f)), LNV_WINDOW_HIT_CLIENT);
        LNV_CHECK_EQ_U64(cas.allocs - ha0, 0u);
        LNV_CHECK_EQ_U64(cas.reallocs - hr0, 0u);
    }

    /* Inherited PROPERTY_CHANGED on child when root foreground changes (#86 follow-up)! */
    memset(&inh_rec, 0, sizeof(inh_rec));
    LNV_CHECK_OK(lnv_node_on(ui, search, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, inh_prop_cb, &inh_rec, NULL));
    LNV_CHECK_OK(lnv_node_set_color(ui, root, LNV_PROP_FOREGROUND, lnv_color8(200u, 10u, 10u, 255u)));
    p5_step(ui, 800.0f, 600.0f, 20 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(inh_rec.fg_hits, 1u);
    LNV_CHECK_EQ_U64(inh_rec.old_r, 10u);
    LNV_CHECK_EQ_U64(inh_rec.new_r, 200u);

    /* Hovering inside a subtree-themed branch performs 0 allocations (#84 follow-up)! */
    for (i = 0u; i < 2u; ++i) {
        int64_t t = (100 + (int64_t)i * 20) * LNV_NS_PER_MS;
        ev = p5_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, 20.0f, 110.0f, t);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        p5_step(ui, 800.0f, 600.0f, t);
        ev = p5_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, 500.0f, 500.0f, t + 10);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        p5_step(ui, 800.0f, 600.0f, t + 10);
    }
    {
        uint64_t a0 = cas.allocs;
        uint64_t r0 = cas.reallocs;
        for (i = 0u; i < 15u; ++i) {
            int64_t t = (500 + (int64_t)i * 20) * LNV_NS_PER_MS;
            ev = p5_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, 20.0f, 110.0f, t);
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            p5_step(ui, 800.0f, 600.0f, t);
            ev = p5_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, 500.0f, 500.0f, t + 10);
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            p5_step(ui, 800.0f, 600.0f, t + 10);
        }
        LNV_CHECK_EQ_U64(cas.allocs - a0, 0u);
        LNV_CHECK_EQ_U64(cas.reallocs - r0, 0u);
    }

    lnv_theme_release(dark);
    lnv_ui_destroy(ui);

    /* 3. Real Render2D draw recording (zIndex order, read-only draw guard, overlay popup drawn last). */
    {
        LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
        LnvGpuDevice *dev = NULL;
        LnvRender2D *r2d = NULL;
        LnvGpuTexture tex = {0u};
        LnvResult gr;
        gdd.backend = LNV_GPU_BACKEND_AUTO;
        gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
        gr = lnv_gpu_device_create(ctx, &gdd, &dev);
        if (gr != LNV_OK) {
            gdd.flags = 0u;
            gr = lnv_gpu_device_create(ctx, &gdd, &dev);
        }
        if (gr == LNV_OK && lnv_render2d_create(dev, NULL, &r2d) == LNV_OK) {
            LnvGpuTextureDesc tdesc;
            LnvUiDesc ud = lnv_ui_desc_default();
            LnvNode p_low, p_high, p_pop;
            uint32_t order[8];
            uint32_t order_cnt = 0u;
            static const LnvWidgetCallbacks probe_cb = {
                (uint32_t)sizeof(LnvWidgetCallbacks), NULL, NULL, NULL, NULL, probe_draw_cb, NULL, NULL, NULL, NULL,
                NULL, NULL, NULL, NULL, NULL
            };
            memset(&tdesc, 0, sizeof(tdesc));
            tdesc.size = (uint32_t)sizeof(tdesc);
            tdesc.width = 256u;
            tdesc.height = 256u;
            tdesc.format = LNV_GPU_FORMAT_RGBA8_UNORM;
            tdesc.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
            LNV_REQUIRE(lnv_gpu_texture_create(dev, &tdesc, NULL, &tex) == LNV_OK);

            ud.render2d = r2d;
            LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);

            DrawProbeState st_low, st_high, st_pop;
            memset(&wd, 0, sizeof(wd));
            wd.size = (uint32_t)sizeof(wd);
            wd.name = "DrawProbe";
            wd.base = "Control";
            wd.content = LNV_CONTENT_NONE;
            wd.callbacks = &probe_cb;
            LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &probe_cls) == LNV_OK);

            LNV_REQUIRE(lnv_node_create(ui, probe_cls, &p_high) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, probe_cls, &p_low) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, probe_cls, &p_pop) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), p_high) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), p_low) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, p_high, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, p_high, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
            LNV_CHECK_OK(lnv_node_set_int(ui, p_high, LNV_PROP_Z_INDEX, 10));
            LNV_CHECK_OK(lnv_node_set_length(ui, p_low, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, p_low, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
            LNV_CHECK_OK(lnv_node_set_int(ui, p_low, LNV_PROP_Z_INDEX, 1));
            LNV_CHECK_OK(lnv_node_set_length(ui, p_pop, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, p_pop, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));

            memset(&st_low, 0, sizeof(st_low));
            memset(&st_high, 0, sizeof(st_high));
            memset(&st_pop, 0, sizeof(st_pop));
            st_low.tag = 1u;
            st_low.order = order;
            st_low.count = &order_cnt;
            st_high.tag = 2u;
            st_high.order = order;
            st_high.count = &order_cnt;
            st_pop.tag = 3u;
            st_pop.order = order;
            st_pop.count = &order_cnt;
            lnv_node_set_user(ui, p_low, &st_low);
            lnv_node_set_user(ui, p_high, &st_high);
            lnv_node_set_user(ui, p_pop, &st_pop);

            {
                LnvPopupDesc pd = lnv_popup_desc_default();
                pd.content = p_pop;
                pd.placement = LNV_POPUP_CENTER;
                LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
            }
            p5_step(ui, 256.0f, 256.0f, 10 * LNV_NS_PER_MS);

            {
                LnvRender2DTarget rt;
                LnvCanvas *canvas = NULL;
                memset(&rt, 0, sizeof(rt));
                rt.size = (uint32_t)sizeof(rt);
                rt.texture = tex;
                rt.content_scale = 1.0f;
                rt.load = LNV_GPU_LOAD_CLEAR;
                rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
                LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
                LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
                LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
                LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
                LNV_CHECK_OK(lnv_gpu_end_frame(dev));
            }

            /* Ascending zIndex order: p_low(z=1) -> p_high(z=10) -> popup(overlay last)! */
            LNV_CHECK_EQ_U64(order_cnt, 3u);
            LNV_CHECK_EQ_U64(order[0], 1u);
            LNV_CHECK_EQ_U64(order[1], 2u);
            LNV_CHECK_EQ_U64(order[2], 3u);
            /* Mutating inside draw callback returned LNV_ERR_PRECONDITION! */
            LNV_CHECK_EQ_INT(st_low.mutate_res, LNV_ERR_PRECONDITION);

            lnv_ui_destroy(ui);
            lnv_gpu_texture_destroy(dev, tex);
            lnv_render2d_destroy(r2d);
            lnv_gpu_device_destroy(dev);
        } else {
            if (r2d != NULL) lnv_render2d_destroy(r2d);
            if (dev != NULL) lnv_gpu_device_destroy(dev);
        }
    }

    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void rfc15_dummy_handler_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    uint32_t *cnt = (uint32_t *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (cnt != NULL) (*cnt)++;
}

static void test_rfc0015_paths_handlers_and_array_store(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvStore *st = NULL;
    LnvModel *m = NULL;
    LnvUi *ui = NULL;
    LnvNode root, p1, p2, b1, b2, deep;
    LnvValue v, out;
    PrefixRec rec_tracks, rec_item;
    uint64_t tok_tracks = 0u, tok_item = 0u;
    uint32_t dummy = 0u;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* 1. LnvStore array index paths & '[' boundary prefix notifications (RFC-0015 §2.6). */
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    m = lnv_store_model(st);

    v = p5_val_str("Nocturne");
    LNV_CHECK_OK(lnv_store_set(st, "tracks[0].name", &v));
    LNV_CHECK_OK(lnv_store_set(st, "tracks[3].name", &v));
    LNV_CHECK_OK(lnv_store_set(st, "matrix[0][1]", &v));
    /* Invalid array syntax rejected. */
    LNV_CHECK_EQ_INT(lnv_store_set(st, "[0].name", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_store_set(st, "tracks[].name", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_store_set(st, "tracks[01].name", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_store_set(st, "tracks[-1].name", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_store_set(st, "tracks[3]name", &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_store_set(st, "tracks[2147483648]", &v), LNV_ERR_INVALID_ARGUMENT);

    memset(&rec_tracks, 0, sizeof(rec_tracks));
    memset(&rec_item, 0, sizeof(rec_item));
    LNV_REQUIRE(m->vtbl->subscribe(m, "tracks", prefix_cb, &rec_tracks, &tok_tracks) == LNV_OK);
    LNV_REQUIRE(m->vtbl->subscribe(m, "tracks[3]", prefix_cb, &rec_item, &tok_item) == LNV_OK);

    v = p5_val_str("Prelude");
    LNV_CHECK_OK(lnv_store_set(st, "tracks[3].name", &v));
    LNV_CHECK_EQ_U64(rec_tracks.count, 1u);
    LNV_CHECK(strcmp(rec_tracks.last_path, "tracks[3].name") == 0);
    LNV_CHECK_EQ_U64(rec_item.count, 1u);
    LNV_CHECK_OK(lnv_store_get(st, "tracks[3].name", &out));
    LNV_CHECK(strcmp(out.u.str.ptr, "Prelude") == 0);

    /* "tracks2" must NOT notify "tracks" subscriber. */
    LNV_CHECK_OK(lnv_store_set(st, "tracks2", &v));
    LNV_CHECK_EQ_U64(rec_tracks.count, 1u);
    /* "tracks.count" MUST notify "tracks", NOT "tracks[3]". */
    v = p5_val_f32(4.0f);
    LNV_CHECK_OK(lnv_store_set(st, "tracks.count", &v));
    LNV_CHECK_EQ_U64(rec_tracks.count, 2u);
    LNV_CHECK_EQ_U64(rec_item.count, 1u);

    m->vtbl->unsubscribe(m, tok_tracks);
    m->vtbl->unsubscribe(m, tok_item);
    lnv_store_destroy(st);

    /* 2. lnv_node_name, lnv_node_set_name rejecting '/', and lnv_ui_find multi-segment paths (RFC-0015 §5.1). */
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    root = lnv_ui_root(ui);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &p1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &p2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &b1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &b2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &deep) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, p1));
    LNV_CHECK_OK(lnv_node_append(ui, root, p2));
    LNV_CHECK_OK(lnv_node_append(ui, p1, b1));
    LNV_CHECK_OK(lnv_node_append(ui, p2, b2));
    LNV_CHECK_OK(lnv_node_append(ui, b2, deep));

    LNV_CHECK(lnv_node_name(ui, p1) == NULL);
    LNV_CHECK_EQ_INT(lnv_node_set_name(ui, p1, "bad/name"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_node_name(ui, p1) == NULL);

    LNV_CHECK_OK(lnv_node_set_name(ui, p1, "left"));
    LNV_CHECK_OK(lnv_node_set_name(ui, p2, "player"));
    LNV_CHECK_OK(lnv_node_set_name(ui, b1, "playBtn"));
    LNV_CHECK_OK(lnv_node_set_name(ui, b2, "playBtn"));
    LNV_CHECK_OK(lnv_node_set_name(ui, deep, "icon"));

    LNV_CHECK(strcmp(lnv_node_name(ui, p2), "player") == 0);
    LNV_CHECK(lnv_node_eq(lnv_ui_find(ui, (LnvNode){0}, "playBtn"), b1));
    LNV_CHECK(lnv_node_eq(lnv_ui_find(ui, (LnvNode){0}, "player/playBtn"), b2));
    LNV_CHECK(lnv_node_eq(lnv_ui_find(ui, (LnvNode){0}, "player/playBtn/icon"), deep));
    /* Empty segments rejected. */
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "/player")));
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "player/")));
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "player//playBtn")));
    /* Strict descendant for seg >= 1: "player/player" must not match p2 itself. */
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "player/player")));
    /* Empty string clears name. */
    LNV_CHECK_OK(lnv_node_set_name(ui, p1, ""));
    LNV_CHECK(lnv_node_name(ui, p1) == NULL);

    /* 3. lnv_ui_register_handler / unregister_handler (RFC-0015 §5.2). */
    LNV_CHECK_EQ_INT(lnv_ui_register_handler(ui, "", rfc15_dummy_handler_, &dummy), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_register_handler(ui, "onPlay", NULL, &dummy), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_ui_register_handler(ui, "onPlay", rfc15_dummy_handler_, &dummy));
    LNV_CHECK_EQ_INT(lnv_ui_register_handler(ui, "onPlay", rfc15_dummy_handler_, &dummy), LNV_ERR_ALREADY_EXISTS);
    lnv_ui_unregister_handler(ui, "onPlay");
    lnv_ui_unregister_handler(ui, "onPlay"); /* idempotent no-op */
    LNV_CHECK_OK(lnv_ui_register_handler(ui, "onPlay", rfc15_dummy_handler_, &dummy));

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(ui_binding) = {
    {"ui.binding.store_paths_prefix_and_limits", test_store_paths_prefix_and_limits},
    {"ui.binding.one_way_batching_two_way_converter_and_clear", test_binding_batching_two_way_converter_and_clear},
    {"ui.binding.rfc0015_paths_handlers_and_array_store", test_rfc0015_paths_handlers_and_array_store},
};
LNV_TEST_SUITE_COUNT(ui_binding);

LNV_TEST_SUITE(ui_popup) = {
    {"ui.popup.placement_flip_clamp_modal_and_dismiss", test_popup_placement_flip_clamp_modal_and_dismiss},
    {"ui.popup.inheritance_theme_rtl_and_dynamic_update", test_popup_inheritance_theme_rtl_and_dynamic_update},
};
LNV_TEST_SUITE_COUNT(ui_popup);

LNV_TEST_SUITE(ui_semantics) = {
    {"ui.semantics.derivation_hoisting_and_actions", test_semantics_derivation_hoisting_and_actions},
};
LNV_TEST_SUITE_COUNT(ui_semantics);

LNV_TEST_SUITE(ui_draw) = {
    {"ui.draw.window_chrome_inherited_prop_and_draw", test_window_chrome_inherited_prop_and_draw},
};
LNV_TEST_SUITE_COUNT(ui_draw);
