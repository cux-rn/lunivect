/*
 * Lunivect UI - Data binding, popups/overlay, derived semantics, draw recording & custom chrome
 * hit-testing tests (T2-UI-01 PR 5/5, RFC-0011 §2, §9, §10, §11, §14, §15.2).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

#include <lunivect/ui.h>
#include <lunivect/ui_pickers.h>
#include <lunivect/ui_pro.h>
#include <lunivect/ui_widgets.h>
#include <lunivect/ui_workbench.h>
#include "ui_internal.h"
#include "ui_gpu.h"

#include <math.h>
#include <stdio.h>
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

/* lnv_store_set without a LnvValue around the value. */
static void test_store_set_of_each_type(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvStore *st = NULL;
    LnvValue v;
    char text[8] = "wei\xC3\x9F";
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    LNV_CHECK_OK(lnv_store_set_bool(st, "a.on", true));
    LNV_CHECK(lnv_store_get(st, "a.on", &v) == LNV_OK && v.type == LNV_VALUE_BOOL && v.u.b);
    LNV_CHECK_OK(lnv_store_set_int(st, "a.count", -7));
    LNV_CHECK(lnv_store_get(st, "a.count", &v) == LNV_OK && v.type == LNV_VALUE_INT32 && v.u.i == -7);
    LNV_CHECK_OK(lnv_store_set_float(st, "a.part", 0.25f));
    LNV_CHECK(lnv_store_get(st, "a.part", &v) == LNV_OK && v.type == LNV_VALUE_FLOAT && v.u.f == 0.25f);
    LNV_CHECK_OK(lnv_store_set_string(st, "a.name", text));
    text[0] = 'x'; /* it has been copied */
    LNV_CHECK(lnv_store_get(st, "a.name", &v) == LNV_OK && v.type == LNV_VALUE_STRING && v.u.str.len == 5u && memcmp(v.u.str.ptr, "wei\xC3\x9F", 5u) == 0);
    LNV_CHECK_OK(lnv_store_set_string(st, "a.name", NULL));
    LNV_CHECK(lnv_store_get(st, "a.name", &v) == LNV_OK && v.type == LNV_VALUE_STRING && v.u.str.len == 0u);
    LNV_CHECK(lnv_store_set_string(st, "a.name", "\xFF") != LNV_OK); /* as lnv_store_set */
    LNV_CHECK_EQ_INT(lnv_store_set_int(NULL, "a", 1), LNV_ERR_INVALID_ARGUMENT);
    lnv_store_destroy(st);
    lnv_context_destroy(ctx);
}

/* [10#8] Store strings are validated as UTF-8 only, so they may contain NUL bytes. They must be freed with the
   size they were allocated with (the tracking allocator panics otherwise), not with strlen() + 1. */
static void test_store_string_with_nul_bytes(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvStore *st = NULL;
    LnvValue v, out;

    lnv_tracking_allocator_init(&tracker, NULL);
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);

    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = "a\0b";
    v.u.str.len = 3u;
    LNV_CHECK_OK(lnv_store_set(st, "text", &v));
    memset(&out, 0, sizeof(out));
    LNV_CHECK_OK(lnv_store_get(st, "text", &out));
    LNV_CHECK(out.type == LNV_VALUE_STRING && out.u.str.len == 3u && memcmp(out.u.str.ptr, "a\0b", 3u) == 0);

    v.u.str.ptr = "xyz"; /* replaces (frees) the value above */
    LNV_CHECK_OK(lnv_store_set(st, "text", &v));
    v.u.str.ptr = "\0\0";
    v.u.str.len = 2u;
    LNV_CHECK_OK(lnv_store_set(st, "text", &v)); /* freed by lnv_store_destroy */

    lnv_store_destroy(st);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats stats;
        lnv_tracking_allocator_stats(&tracker, &stats);
        LNV_CHECK_EQ_U64(stats.live_count, 0u);
    }
    lnv_tracking_allocator_destroy(&tracker);
}

/* [28#27] A model change whose binding cannot be queued (OOM) used to leave the binding marked dirty but out of
   the queue, so it ignored every later change. The value must arrive with the next update and later changes too. */
static void qa_count_change(void *user, const char *path)
{
    LNV_UNUSED(path);
    (*(uint32_t *)user)++;
}

static void test_binding_queue_oom(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvStore *st = NULL;
    LnvModel *m;
    LnvUi *ui = NULL;
    LnvNode node = {0u};
    LnvBindingDesc bd;
    LnvValue v;
    uint64_t tok = 0u;
    uint32_t y_changes = 0u;

    lnv_tracking_allocator_init(&tracker, NULL);
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    m = lnv_store_model(st);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &node) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), node) == LNV_OK);

    v = p5_val_f32(1.0f);
    LNV_CHECK_OK(lnv_store_set(st, "x", &v));
    bd = lnv_binding_desc_default();
    bd.model = m;
    bd.path = "x";
    bd.mode = LNV_BINDING_ONE_WAY;
    LNV_CHECK_OK(lnv_node_bind(ui, node, LNV_PROP_OPACITY, &bd, NULL));
    LNV_CHECK_OK(lnv_ui_update(ui));
    /* Warm the store's notification scratch through another path, so the failing allocation below is the
       binding queue (which has never been used). */
    LNV_CHECK_OK(m->vtbl->subscribe(m, "y", qa_count_change, &y_changes, &tok));
    LNV_CHECK_OK(lnv_store_set(st, "y", &v));
    LNV_CHECK_EQ_U64(y_changes, 1u);

    v = p5_val_f32(0.5f);
    lnv_tracking_allocator_fail_after(&tracker, 0);
    LNV_CHECK_OK(lnv_store_set(st, "x", &v));
    lnv_tracking_allocator_fail_after(&tracker, -1);
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, node, LNV_PROP_OPACITY), 0.5f, 1e-5f);

    v = p5_val_f32(0.25f);
    LNV_CHECK_OK(lnv_store_set(st, "x", &v));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, node, LNV_PROP_OPACITY), 0.25f, 1e-5f);

    m->vtbl->unsubscribe(m, tok);
    lnv_ui_destroy(ui);
    lnv_store_destroy(st);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats stats;
        lnv_tracking_allocator_stats(&tracker, &stats);
        LNV_CHECK_EQ_U64(stats.live_count, 0u);
    }
    lnv_tracking_allocator_destroy(&tracker);
}

/* [28#27] lnv_store_set must not report success while dropping change notifications: when the notification list
   cannot grow it fails before changing anything. */
/* An update without memory for a new value says so, and the next one has it. */
static void test_binding_apply_oom(void)
{
    static const char longer[] = "another text, longer than before, that is not in the pool";
    int overflow;
    for (overflow = 0; overflow < 2; ++overflow) { /* 1: all bindings are asked again, because of an earlier failure */
        int64_t at;
        bool done = false;
        int failed = 0;
        for (at = 0; at < 60 && !done; ++at) {
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            LnvContextDesc cd = lnv_context_desc_default();
            LnvBindingDesc bd = lnv_binding_desc_default();
            LnvTrackingAllocator tr;
            LnvAllocStats st0, st1;
            LnvContext *ctx = NULL;
            LnvStore *store = NULL;
            LnvUi *ui = NULL;
            LnvNode col = {0u}, t = {0u}, u = {0u};
            LnvValue v = p5_val_str("one");
            LnvResult r;
            lnv_tracking_allocator_init(&tr, NULL);
            cd.allocator = &tr.iface;
            LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
            LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
            LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
            LNV_CHECK_OK(lnv_store_set(store, "a", &v));
            LNV_CHECK_OK(lnv_store_set(store, "b", &v));
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &t));
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &u));
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
            LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));
            LNV_CHECK_OK(lnv_node_append(ui, col, t));
            LNV_CHECK_OK(lnv_node_append(ui, col, u));
            bd.model = lnv_store_model(store);
            bd.path = "a";
            LNV_CHECK_OK(lnv_node_bind(ui, t, LNV_PROP_TEXT, &bd, NULL));
            bd.path = "b";
            LNV_CHECK_OK(lnv_node_bind(ui, u, LNV_PROP_TEXT, &bd, NULL));
            p5_step(ui, 100.0f, 100.0f, 1000000LL);
            v = p5_val_str(longer);
            LNV_CHECK_OK(lnv_store_set(store, "a", &v));
            v = p5_val_str("two, which is quite long as well, but not the same");
            LNV_CHECK_OK(lnv_store_set(store, "b", &v));
            fi.width = fi.height = 100.0f;
            fi.content_scale = 1.0f;
            fi.time_ns = 2000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            if (overflow == 1) {
                lnv_tracking_allocator_fail_after(&tr, 0);
                LNV_CHECK_EQ_INT(lnv_ui_update(ui), LNV_ERR_OUT_OF_MEMORY);
                lnv_tracking_allocator_fail_after(&tr, -1);
                LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
            }
            lnv_tracking_allocator_stats(&tr, &st0);
            lnv_tracking_allocator_fail_after(&tr, at);
            r = lnv_ui_update(ui);
            lnv_tracking_allocator_fail_after(&tr, -1);
            lnv_tracking_allocator_stats(&tr, &st1);
            done = st0.failed_count == st1.failed_count;
            if (!done) failed++;
            if (r != (done ? LNV_OK : LNV_ERR_OUT_OF_MEMORY)) lnv_test_failf(__FILE__, __LINE__, "allocation %d: %d", (int)at, (int)r);
            if (!done) LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
            p5_step(ui, 100.0f, 100.0f, 3000000LL);
            if (strcmp(lnv_node_get_string(ui, t, LNV_PROP_TEXT, NULL), longer) != 0 ||
                strncmp(lnv_node_get_string(ui, u, LNV_PROP_TEXT, NULL), "two", 3u) != 0) {
                lnv_test_failf(__FILE__, __LINE__, "%d, allocation %d: \"%s\", \"%s\"", overflow, (int)at,
                               lnv_node_get_string(ui, t, LNV_PROP_TEXT, NULL), lnv_node_get_string(ui, u, LNV_PROP_TEXT, NULL));
            }
            lnv_ui_destroy(ui);
            lnv_store_destroy(store);
            lnv_context_destroy(ctx);
            lnv_tracking_allocator_destroy(&tr);
        }
        LNV_CHECK(done && failed >= 2);
    }
}

/* One value did not arrive. The other bindings are not asked again: what the user has typed into a field with a one-way
 * binding, and what the application has set there, stays. */
static void test_binding_apply_oom_leaves_the_others(void)
{
    int64_t round;
    int failed[2] = {0, 0};
    for (round = 0; round < 24; ++round) {
        const bool in_set = round >= 12; /* the change of the model finds no memory, or the update after it */
        const int64_t at = round % 12;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvContextDesc cd = lnv_context_desc_default();
        LnvBindingDesc bd = lnv_binding_desc_default();
        LnvTrackingAllocator tr;
        LnvContext *ctx = NULL;
        LnvStore *store = NULL;
        LnvUi *ui = NULL;
        LnvNode col = {0u}, field = {0u}, set = {0u}, late = {0u};
        LnvValue v = p5_val_str("AA");
        LnvEvent ev;
        LnvResult r;
        lnv_tracking_allocator_init(&tr, NULL);
        cd.allocator = &tr.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
        LNV_CHECK_OK(lnv_store_set(store, "a", &v));
        LNV_CHECK_OK(lnv_store_set(store, "b", &v));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &field));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &set));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &late));
        LNV_CHECK_OK(lnv_node_append(ui, col, field));
        LNV_CHECK_OK(lnv_node_append(ui, col, set));
        LNV_CHECK_OK(lnv_node_append(ui, col, late));
        bd.model = lnv_store_model(store);
        bd.path = "a";
        LNV_CHECK_OK(lnv_node_bind(ui, field, LNV_PROP_TEXT, &bd, NULL));
        LNV_CHECK_OK(lnv_node_bind(ui, set, LNV_PROP_TEXT, &bd, NULL));
        bd.path = "b";
        LNV_CHECK_OK(lnv_node_bind(ui, late, LNV_PROP_TEXT, &bd, NULL));
        p5_step(ui, 200.0f, 200.0f, 1000000LL);
        LNV_CHECK_OK(lnv_node_focus(ui, field, LNV_FOCUS_PROGRAM));
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TEXT_INPUT;
        ev.timestamp_ns = 1500000LL;
        ev.u.text.text = "typed";
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        LNV_CHECK_OK(lnv_node_set_string(ui, set, LNV_PROP_TEXT, "mine"));
        p5_step(ui, 200.0f, 200.0f, 2000000LL);
        LNV_CHECK(strstr(lnv_node_get_string(ui, field, LNV_PROP_TEXT, NULL), "typed") != NULL);
        v = p5_val_str("a new text for the last one, and a long one, so that it needs memory");
        if (in_set) lnv_tracking_allocator_fail_after(&tr, at);
        r = lnv_store_set(store, "b", &v);
        lnv_tracking_allocator_fail_after(&tr, -1);
        if (r != LNV_OK) {
            failed[1]++;
            LNV_CHECK_OK(lnv_store_set(store, "b", &v));
        }
        fi.width = fi.height = 200.0f;
        fi.content_scale = 1.0f;
        fi.time_ns = 3000000LL;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        if (!in_set) lnv_tracking_allocator_fail_after(&tr, at);
        r = lnv_ui_update(ui);
        lnv_tracking_allocator_fail_after(&tr, -1);
        if (r != LNV_OK) failed[0]++;
        p5_step(ui, 200.0f, 200.0f, 4000000LL);
        LNV_CHECK(strstr(lnv_node_get_string(ui, field, LNV_PROP_TEXT, NULL), "typed") != NULL);
        LNV_CHECK(strcmp(lnv_node_get_string(ui, set, LNV_PROP_TEXT, NULL), "mine") == 0);
        LNV_CHECK(strstr(lnv_node_get_string(ui, late, LNV_PROP_TEXT, NULL), "a new text") != NULL);
        LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));
        lnv_ui_destroy(ui);
        lnv_store_destroy(store);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
    }
    LNV_CHECK(failed[0] >= 1 && failed[0] < 12);
    LNV_CHECK(failed[1] < 11);
}

static void test_store_set_notify_oom(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvStore *st = NULL;
    LnvModel *m;
    LnvValue v, out;
    uint64_t tok = 0u;
    uint32_t changes = 0u;

    lnv_tracking_allocator_init(&tracker, NULL);
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    m = lnv_store_model(st);
    v = p5_val_f32(1.0f);
    LNV_CHECK_OK(lnv_store_set(st, "a.b", &v));
    LNV_CHECK_OK(m->vtbl->subscribe(m, "a", qa_count_change, &changes, &tok));

    v = p5_val_f32(2.0f);
    lnv_tracking_allocator_fail_after(&tracker, 0);
    LNV_CHECK_EQ_INT(lnv_store_set(st, "a.b", &v), LNV_ERR_OUT_OF_MEMORY);
    lnv_tracking_allocator_fail_after(&tracker, -1);
    LNV_CHECK_EQ_U64(changes, 0u);
    LNV_CHECK_OK(lnv_store_get(st, "a.b", &out));
    LNV_CHECK_NEAR(out.u.f, 1.0f, 1e-6f);

    LNV_CHECK_OK(lnv_store_set(st, "a.b", &v));
    LNV_CHECK_EQ_U64(changes, 1u);
    LNV_CHECK_OK(lnv_store_get(st, "a.b", &out));
    LNV_CHECK_NEAR(out.u.f, 2.0f, 1e-6f);

    m->vtbl->unsubscribe(m, tok);
    lnv_store_destroy(st);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats stats;
        lnv_tracking_allocator_stats(&tracker, &stats);
        LNV_CHECK_EQ_U64(stats.live_count, 0u);
    }
    lnv_tracking_allocator_destroy(&tracker);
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
    /* RFC-0011 §9 Rule 2 (KI-2138): set() notified, so one get() checks whether the model kept 0.7f. */
    LNV_CHECK_EQ_U64(cm.get_calls, 1u);
    LNV_CHECK_OK(lnv_store_get(st, "scaled", &v));
    LNV_CHECK_NEAR(v.u.f, 0.7f, 1e-5f); /* 0.35 * 2.0 */
    /* Echo from store_set matched written value and was suppressed: update must perform 0 pulls! */
    cm.get_calls = 0u;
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

/* ---- Re-entrancy regressions (T5-QA-01 [10#2]) ---------------------------------------------- */

#define RE_ACT_NONE 0
#define RE_ACT_UNSUBSCRIBE 1 /* lnv_ui_unsubscribe(sub) */
#define RE_ACT_CLEAR 2       /* lnv_node_clear(node, prop): also cancels the binding */
#define RE_ACT_DESTROY 3     /* lnv_node_destroy(node) */

typedef struct ReBindCtl {
    LnvUi *ui;
    LnvNode node;
    LnvPropId prop;
    LnvSubscription sub;
    int action;
    bool on_to_model; /* run `action` in this conversion direction only */
    uint32_t calls;
} ReBindCtl;

static void re_bind_act(ReBindCtl *c)
{
    int a = c->action;
    c->action = RE_ACT_NONE;
    if (a == RE_ACT_UNSUBSCRIBE) {
        lnv_ui_unsubscribe(c->ui, c->sub);
    } else if (a == RE_ACT_CLEAR) {
        (void)lnv_node_clear(c->ui, c->node, c->prop);
    } else if (a == RE_ACT_DESTROY) {
        lnv_node_destroy(c->ui, c->node);
    }
}

static LnvResult re_bind_convert(void *user, const LnvValue *in, LnvValue *out, bool to_model)
{
    ReBindCtl *c = (ReBindCtl *)user;
    c->calls++;
    *out = *in;
    if (c->action != RE_ACT_NONE && to_model == c->on_to_model) re_bind_act(c);
    return LNV_OK;
}

static void re_bind_store_cb(void *user, const char *path)
{
    LNV_UNUSED(path);
    re_bind_act((ReBindCtl *)user);
}

/* A model that still needs the path after it has told the others: they may have taken the binding away. */
typedef struct PathModel {
    LnvModel base;
    LnvValue value;
    ReBindCtl *c;
    char last[32];
} PathModel;

static LnvResult path_model_get(LnvModel *m, const char *path, LnvValue *out)
{
    LNV_UNUSED(path);
    *out = ((PathModel *)m)->value;
    return LNV_OK;
}

static LnvResult path_model_set(LnvModel *m, const char *path, const LnvValue *v)
{
    PathModel *pm = (PathModel *)m;
    pm->value = *v;
    re_bind_act(pm->c);
    snprintf(pm->last, sizeof(pm->last), "%s", path);
    return LNV_OK;
}

static LnvResult path_model_subscribe(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(path);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}

static void path_model_unsubscribe(LnvModel *m, uint64_t token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(token);
}

static void *wipe_alloc(void *user, size_t size, size_t align)
{
    LNV_UNUSED(user);
    return lnv_alloc(lnv_default_allocator(), size, align);
}

static void *wipe_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    LNV_UNUSED(user);
    return lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
}

static void wipe_free(void *user, void *ptr, size_t size, size_t align)
{
    LNV_UNUSED(user);
    if (ptr != NULL) memset(ptr, 'x', size);
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

/* The path is good until `set` returns, also if the binding is gone before that (KI-2238). */
static void test_binding_path_outlives_binding(void)
{
    static const LnvModelVtbl vtbl = {(uint32_t)sizeof(LnvModelVtbl), path_model_get, path_model_set, path_model_subscribe,
                                      path_model_unsubscribe};
    LnvAllocator wipe = lnv_allocator_init();
    LnvContextDesc cd = lnv_context_desc_default();
    int action;
    wipe.alloc = wipe_alloc;
    wipe.realloc = wipe_realloc;
    wipe.free = wipe_free;
    cd.allocator = &wipe;
    for (action = RE_ACT_NONE; action <= RE_ACT_CLEAR; ++action) {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvBindingDesc bd = lnv_binding_desc_default();
        LnvNode n = {0u};
        PathModel pm;
        ReBindCtl c;
        LnvValue v;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &n) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), n) == LNV_OK);
        memset(&c, 0, sizeof(c));
        c.ui = ui;
        c.node = n;
        c.prop = LNV_PROP_OPACITY;
        memset(&pm, 0, sizeof(pm));
        pm.base.vtbl = &vtbl;
        pm.value = p5_val_f32(0.5f);
        pm.c = &c;
        bd.model = &pm.base;
        bd.path = "rows[12].opacity";
        bd.mode = LNV_BINDING_TWO_WAY;
        LNV_CHECK_OK(lnv_node_bind(ui, n, LNV_PROP_OPACITY, &bd, &c.sub));
        c.action = action;
        v = p5_val_f32(0.25f);
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_OPACITY, &v));
        LNV_CHECK_EQ_INT(c.action, RE_ACT_NONE);
        LNV_CHECK(strcmp(pm.last, "rows[12].opacity") == 0);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

/* Binding converters and models are user code: they may cancel the binding or destroy the node while
   the UI is in the middle of applying or writing back a value. */
static void test_binding_reentry_convert_and_model(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvModel *m;
    LnvWidgetClassId box_cls = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root, n1 = {0u};
    LnvBindingDesc bd;
    LnvSubscription sub = {0u};
    ReBindCtl c;
    LnvValue v;
    uint64_t tok = 0u;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    m = lnv_store_model(st);
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "ReBindBox";
    wd.base = "Control";
    wd.content = LNV_CONTENT_NONE;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wd, &box_cls) == LNV_OK);
    root = lnv_ui_root(ui);
    v = p5_val_f32(0.4f);
    LNV_CHECK_OK(lnv_store_set(st, "alpha", &v));

    memset(&c, 0, sizeof(c));
    c.ui = ui;
    c.prop = LNV_PROP_OPACITY;
    bd = lnv_binding_desc_default();
    bd.model = m;
    bd.path = "alpha";
    bd.mode = LNV_BINDING_TWO_WAY;
    bd.convert = re_bind_convert;
    bd.user = &c;

    /* 1. The converter cancels the binding during its own initial pull in lnv_node_bind. */
    LNV_REQUIRE(lnv_node_create(ui, box_cls, &n1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, n1) == LNV_OK);
    c.node = n1;
    c.action = RE_ACT_CLEAR;
    c.on_to_model = false;
    LNV_CHECK_OK(lnv_node_bind(ui, n1, LNV_PROP_OPACITY, &bd, &sub));
    LNV_CHECK_EQ_U64(c.action, RE_ACT_NONE);
    v = p5_val_f32(0.6f);
    LNV_CHECK_OK(lnv_store_set(st, "alpha", &v));
    p5_step(ui, 800.0f, 600.0f, 10 * LNV_NS_PER_MS);
    /* Cancelled before the first value was applied, and not bound any more. */
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, n1, LNV_PROP_OPACITY), LNV_SOURCE_DEFAULT);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, n1, LNV_PROP_OPACITY), 1.0f, 1e-5f);
    lnv_ui_unsubscribe(ui, sub); /* stale: no-op */

    /* 2. The converter cancels the binding while writing a value back to the model. */
    memset(&sub, 0, sizeof(sub));
    LNV_CHECK_OK(lnv_node_bind(ui, n1, LNV_PROP_OPACITY, &bd, &sub));
    c.sub = sub;
    c.action = RE_ACT_UNSUBSCRIBE;
    c.on_to_model = true;
    LNV_CHECK_OK(lnv_node_set_float(ui, n1, LNV_PROP_OPACITY, 0.25f));
    LNV_CHECK_EQ_U64(c.action, RE_ACT_NONE);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, n1, LNV_PROP_OPACITY), 0.25f, 1e-5f);

    /* 3. Another model subscriber cancels the binding while the model->set write-back runs. */
    memset(&sub, 0, sizeof(sub));
    LNV_CHECK_OK(lnv_node_bind(ui, n1, LNV_PROP_OPACITY, &bd, &sub));
    LNV_CHECK_OK(m->vtbl->subscribe(m, "alpha", re_bind_store_cb, &c, &tok));
    c.sub = sub;
    c.action = RE_ACT_UNSUBSCRIBE;
    LNV_CHECK_OK(lnv_node_set_float(ui, n1, LNV_PROP_OPACITY, 0.75f));
    LNV_CHECK_EQ_U64(c.action, RE_ACT_NONE);
    m->vtbl->unsubscribe(m, tok);

    /* 4. The converter destroys the bound node while lnv_ui_update applies a model change. */
    memset(&sub, 0, sizeof(sub));
    LNV_CHECK_OK(lnv_node_bind(ui, n1, LNV_PROP_OPACITY, &bd, &sub));
    c.action = RE_ACT_DESTROY;
    c.on_to_model = false;
    v = p5_val_f32(0.9f);
    LNV_CHECK_OK(lnv_store_set(st, "alpha", &v));
    p5_step(ui, 800.0f, 600.0f, 20 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(c.action, RE_ACT_NONE);
    LNV_CHECK(!lnv_node_is_valid(ui, n1));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 0u);

    /* 5. The converter destroys the node during the initial pull of lnv_node_bind. */
    LNV_REQUIRE(lnv_node_create(ui, box_cls, &n1) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, n1) == LNV_OK);
    c.node = n1;
    c.action = RE_ACT_DESTROY;
    c.on_to_model = false;
    memset(&sub, 0, sizeof(sub));
    (void)lnv_node_bind(ui, n1, LNV_PROP_OPACITY, &bd, &sub);
    LNV_CHECK_EQ_U64(c.action, RE_ACT_NONE);
    LNV_CHECK(!lnv_node_is_valid(ui, n1));
    p5_step(ui, 800.0f, 600.0f, 30 * LNV_NS_PER_MS);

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

/* KI-2110: below and above, the popup begins where a line of text begins: at the right edge of the anchor from right to left.
 * The offset is turned as well. */
static void test_popup_below_above_begin_at_the_leading_edge(void)
{
    static const struct { LnvPopupPlacement placement; bool rtl; float w, dx, anchor_y, want_x, want_y; } cases[] = {
        {LNV_POPUP_BELOW, false, 280.0f, 0.0f, 100.0f, 400.0f, 130.0f}, /* the anchor: 400..500 */
        {LNV_POPUP_BELOW, true, 280.0f, 0.0f, 100.0f, 220.0f, 130.0f},
        {LNV_POPUP_BELOW, false, 40.0f, 10.0f, 100.0f, 410.0f, 130.0f},
        {LNV_POPUP_BELOW, true, 40.0f, 10.0f, 100.0f, 450.0f, 130.0f},
        {LNV_POPUP_BELOW, true, 100.0f, 0.0f, 100.0f, 400.0f, 130.0f},
        {LNV_POPUP_ABOVE, false, 280.0f, 0.0f, 300.0f, 400.0f, 250.0f},
        {LNV_POPUP_ABOVE, true, 280.0f, 0.0f, 300.0f, 220.0f, 250.0f},
        {LNV_POPUP_ABOVE, true, 40.0f, 10.0f, 300.0f, 450.0f, 250.0f},
        {LNV_POPUP_BELOW, true, 280.0f, 0.0f, 560.0f, 220.0f, 510.0f}, /* no room below */
        {LNV_POPUP_ABOVE, true, 280.0f, 0.0f, 10.0f, 220.0f, 40.0f},   /* no room above */
        {LNV_POPUP_BELOW, true, 700.0f, 0.0f, 100.0f, 0.0f, 130.0f},   /* no room at the left: as far right as needed */
    };
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvNode abs_p, anchor, pop;
    size_t i;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &abs_p) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &anchor) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &pop) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), abs_p));
    LNV_CHECK_OK(lnv_node_append(ui, abs_p, anchor));
    LNV_CHECK_OK(lnv_node_set_length(ui, anchor, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(400.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, anchor, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, anchor, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pop, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        LnvPopupDesc pd = lnv_popup_desc_default();
        LnvRect b;
        LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, cases[i].rtl ? 2u : 1u));
        LNV_CHECK_OK(lnv_node_set_length(ui, anchor, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(cases[i].anchor_y)));
        LNV_CHECK_OK(lnv_node_set_length(ui, pop, LNV_PROP_WIDTH, lnv_length_dp(cases[i].w)));
        pd.content = pop;
        pd.anchor = anchor;
        pd.placement = cases[i].placement;
        pd.offset = lnv_vec2(cases[i].dx, 0.0f);
        LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
        p5_step(ui, 800.0f, 600.0f, (int64_t)(i + 1u) * 10 * LNV_NS_PER_MS);
        b = lnv_node_window_bounds(ui, anchor);
        LNV_CHECK_NEAR(b.x, 400.0f, 1e-3f);
        b = lnv_node_window_bounds(ui, pop);
        if (b.x != cases[i].want_x || b.y != cases[i].want_y || b.w != cases[i].w) {
            lnv_test_failf(__FILE__, __LINE__, "case %u: at %g, %g, %g wide", (unsigned)i, (double)b.x, (double)b.y, (double)b.w);
        }
        lnv_ui_close_popup(ui, pop);
    }
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

typedef struct P5DestroyRec_ {
    uint32_t focus_gained;
    uint32_t ime_enable_calls;
    bool ime_enabled;
} P5DestroyRec_;

static LnvResult p5_host_ime_(void *user, bool enabled, LnvRect caret_dip)
{
    P5DestroyRec_ *r = (P5DestroyRec_ *)user;
    LNV_UNUSED(caret_dip);
    r->ime_enabled = enabled;
    if (enabled) r->ime_enable_calls++;
    return LNV_OK;
}

static void p5_focus_gained_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((P5DestroyRec_ *)user)->focus_gained++;
}

static void p5_noop_cmd_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    LNV_UNUSED(user);
}

static void p5_click_xy_(LnvUi *ui, float x, float y, LnvPointerButton button, int64_t *ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = ++(*ts);
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = button;
    ev.u.pointer.buttons = LNV_BUTTON_MASK(button);
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.clicks = 1u;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.timestamp_ns = ++(*ts);
    ev.u.pointer.buttons = 0u;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void p5_key_(LnvUi *ui, LnvKey key, LnvKeyMods mods, int64_t *ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ++(*ts);
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_KEY_UP;
    ev.timestamp_ns = ++(*ts);
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

/* KI-374: BELOW/ABOVE align to anchor's leading edge (incl. MenuBar without special-casing); verify ComboBox,
 * context menu, CommandPalette, DateTimePicker, ColorWell, and MenuBar in both LTR and RTL. */
static void test_popup_widgets_and_menu_bar_alignment_ltr_rtl(void)
{
    int dir_i;
    for (dir_i = 0; dir_i < 2; ++dir_i) {
        const bool is_rtl = (dir_i != 0);
        LnvContext *ctx = NULL;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvUi *ui = NULL;
        LnvNode abs_p = {0u}, bar = {0u}, app_pop = {0u}, cb = {0u}, ctx_menu = {0u}, mi = {0u};
        LnvNode pal = {0u}, dtp = {0u}, well = {0u};
        LnvMenuModel *mm = NULL;
        LnvCommand cmd = {0u};
        int64_t ts = 10 * LNV_NS_PER_MS;
        LnvRect anchor_b, pop_b;

        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_widget_date_time_picker(ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_widget_color_well(ui) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, is_rtl ? 2u : 1u));

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &abs_p) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), abs_p));

        /* 1. App popup anchored directly to MenuBar at x=300..700 (KI-374 repro). */
        {
            LnvCommandDesc cdesc = lnv_command_desc_default();
            LnvMenuModelItem m_item, m_top;
            LnvPopupDesc pd = lnv_popup_desc_default();
            cdesc.name = "app.act";
            cdesc.label = "Act";
            cdesc.execute = p5_noop_cmd_;
            LNV_REQUIRE(lnv_ui_command_create(ui, &cdesc, &cmd) == LNV_OK);
            memset(&m_item, 0, sizeof(m_item));
            m_item.kind = LNV_MENU_MODEL_COMMAND;
            m_item.command_name = "app.act";
            memset(&m_top, 0, sizeof(m_top));
            m_top.kind = LNV_MENU_MODEL_SUBMENU;
            m_top.label_utf8 = "File";
            m_top.children = &m_item;
            m_top.child_count = 1u;
            LNV_REQUIRE(lnv_menu_model_create(ctx, &m_top, 1u, &mm) == LNV_OK);

            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_BAR, &bar) == LNV_OK);
            LNV_CHECK_OK(lnv_menu_bar_set_model(ui, bar, mm));
            LNV_CHECK_OK(lnv_node_set_length(ui, bar, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(300.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, bar, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(40.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, bar, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, bar, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
            LNV_CHECK_OK(lnv_node_append(ui, abs_p, bar));

            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &app_pop) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, app_pop, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, app_pop, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);

            pd.content = app_pop;
            pd.anchor = bar;
            pd.placement = LNV_POPUP_BELOW;
            pd.offset = lnv_vec2(0.0f, 0.0f);
            LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            pop_b = lnv_node_window_bounds(ui, app_pop);
            LNV_CHECK_NEAR(pop_b.x, is_rtl ? 580.0f : 300.0f, 1.0f);
            LNV_CHECK_NEAR(pop_b.x + pop_b.w, is_rtl ? 700.0f : 420.0f, 1.0f);
            lnv_ui_close_popup(ui, app_pop);

            /* 2. MenuBar's own dropdown from its first ("File") button aligns with the bar's leading edge. */
            p5_click_xy_(ui, is_rtl ? 690.0f : 310.0f, 55.0f, LNV_BUTTON_LEFT, &ts);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            LNV_REQUIRE(ui->popups.count >= 1u);
            pop_b = lnv_node_window_bounds(ui, LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, ui->popups.count - 1u)->content);
            if (is_rtl) LNV_CHECK_NEAR(pop_b.x + pop_b.w, 700.0f, 1.5f);
            else LNV_CHECK_NEAR(pop_b.x, 300.0f, 1.5f);
            p5_key_(ui, LNV_KEY_ESCAPE, 0u, &ts);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            LNV_CHECK_EQ_U64(ui->popups.count, 0u);
            lnv_node_destroy(ui, app_pop);
        }

        /* 3. ComboBox dropdown aligns with anchor leading edge in both directions. */
        {
            static const char *const k_items[2] = {"Alpha", "Beta"};
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
            LNV_CHECK_OK(lnv_combo_box_set_items(ui, cb, k_items, 2u));
            LNV_CHECK_OK(lnv_node_set_length(ui, cb, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(400.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, cb, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(100.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, cb, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, cb, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
            LNV_CHECK_OK(lnv_node_append(ui, abs_p, cb));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            anchor_b = lnv_node_window_bounds(ui, cb);
            LNV_CHECK_OK(lnv_node_set_bool(ui, cb, LNV_PROP_OPEN, true));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            LNV_REQUIRE(ui->popups.count >= 1u);
            pop_b = lnv_node_window_bounds(ui, LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, ui->popups.count - 1u)->content);
            if (is_rtl) LNV_CHECK_NEAR(pop_b.x + pop_b.w, anchor_b.x + anchor_b.w, 1.0f);
            else LNV_CHECK_NEAR(pop_b.x, anchor_b.x, 1.0f);
            LNV_CHECK_OK(lnv_node_set_bool(ui, cb, LNV_PROP_OPEN, false));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
        }

        /* 4. Context menu opens at the requested pointer position in both directions. */
        {
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU, &ctx_menu) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(ui, mi, LNV_PROP_TEXT, "Copy"));
            LNV_CHECK_OK(lnv_node_append(ui, ctx_menu, mi));
            LNV_CHECK_OK(lnv_menu_open_context(ui, ctx_menu, abs_p, lnv_vec2(450.0f, 150.0f)));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            pop_b = lnv_node_window_bounds(ui, ctx_menu);
            LNV_CHECK_NEAR(pop_b.x, 450.0f, 1.0f);
            LNV_CHECK_NEAR(pop_b.y, 150.0f, 1.0f);
            lnv_ui_close_popup(ui, ctx_menu);
            lnv_node_destroy(ui, ctx_menu);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
        }

        /* 5. CommandPalette stays horizontally centered in the viewport in both directions. */
        {
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMMAND_PALETTE, &pal) == LNV_OK);
            LNV_CHECK_OK(lnv_command_palette_open(ui, pal, LNV_VIEWPORT_MAIN, ""));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            pop_b = lnv_node_window_bounds(ui, pal);
            LNV_CHECK_NEAR(pop_b.x + pop_b.w * 0.5f, 400.0f, 1.0f);
            LNV_CHECK_NEAR(pop_b.y, 72.0f, 1.0f);
            lnv_ui_close_popup(ui, pal);
            lnv_node_destroy(ui, pal);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
        }

        /* 6. DateTimePicker popup (wider than anchor) aligns with anchor leading edge in both directions. */
        {
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DATE_TIME_PICKER, &dtp) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, dtp, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(400.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, dtp, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(100.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, dtp, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, dtp, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
            LNV_CHECK_OK(lnv_node_append(ui, abs_p, dtp));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            anchor_b = lnv_node_window_bounds(ui, dtp);
            LNV_CHECK_OK(lnv_node_set_bool(ui, dtp, LNV_PROP_OPEN, true));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            LNV_REQUIRE(ui->popups.count >= 1u);
            pop_b = lnv_node_window_bounds(ui, LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, ui->popups.count - 1u)->content);
            if (is_rtl) LNV_CHECK_NEAR(pop_b.x + pop_b.w, anchor_b.x + anchor_b.w, 1.0f);
            else LNV_CHECK_NEAR(pop_b.x, anchor_b.x, 1.0f);
            LNV_CHECK_OK(lnv_node_set_bool(ui, dtp, LNV_PROP_OPEN, false));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
        }

        /* 7. ColorWell popup (wider than anchor) aligns with anchor leading edge in both directions. */
        {
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLOR_WELL, &well) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, well, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(400.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, well, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(100.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, well, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, well, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
            LNV_CHECK_OK(lnv_node_append(ui, abs_p, well));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            anchor_b = lnv_node_window_bounds(ui, well);
            LNV_CHECK_OK(lnv_node_set_bool(ui, well, LNV_PROP_OPEN, true));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            LNV_REQUIRE(ui->popups.count >= 1u);
            pop_b = lnv_node_window_bounds(ui, LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, ui->popups.count - 1u)->content);
            if (is_rtl) LNV_CHECK_NEAR(pop_b.x + pop_b.w, anchor_b.x + anchor_b.w, 1.0f);
            else LNV_CHECK_NEAR(pop_b.x, anchor_b.x, 1.0f);
            LNV_CHECK_OK(lnv_node_set_bool(ui, well, LNV_PROP_OPEN, false));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
        }

        lnv_menu_bar_set_model(ui, bar, NULL);
        lnv_menu_model_destroy(mm);
        lnv_ui_destroy(ui);
        lnv_context_destroy(ctx);
    }
}

/* KI-1282: destroying LnvUi while any popup-opening control has a popup open must not restore focus,
 * dispatch FOCUS_GAINED, or re-enable OS IME. */
static void test_popup_destroy_ui_while_open(void)
{
    int kind;
    for (kind = 0; kind < 13; ++kind) {
        LnvContext *ctx = NULL;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUiHostServices host;
        LnvUi *ui = NULL;
        LnvMenuModel *mm = NULL;
        P5DestroyRec_ rec;
        LnvNode col = {0u}, tf = {0u}, w = {0u}, pop = {0u};
        int64_t ts = 10 * LNV_NS_PER_MS;
        uint32_t fg_before, ime_before;

        memset(&rec, 0, sizeof(rec));
        memset(&host, 0, sizeof(host));
        host.size = (uint32_t)sizeof(host);
        host.set_text_input = p5_host_ime_;
        host.user = &rec;
        ud.host = &host;

        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_widget_date_time_picker(ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_widget_color_well(ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_widget_font_picker(ui) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), col) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
        LNV_CHECK_OK(lnv_node_on(ui, tf, LNV_UI_EVENT_FOCUS_GAINED, 0u, p5_focus_gained_cb_, &rec, NULL));

        /* Place target widget BEFORE TextField in Column so its fini runs while TextField is still alive. */
        switch (kind) {
        case 0: /* Raw lnv_ui_open_popup */
            LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &pop) == LNV_OK);
            break;
        case 1: /* MenuBar */
            {
                LnvCommandDesc cdesc = lnv_command_desc_default();
                LnvCommand cmd = {0u};
                LnvMenuModelItem mi, top;
                cdesc.name = "app.act";
                cdesc.label = "Act";
                cdesc.execute = p5_noop_cmd_;
                LNV_REQUIRE(lnv_ui_command_create(ui, &cdesc, &cmd) == LNV_OK);
                memset(&mi, 0, sizeof(mi));
                mi.kind = LNV_MENU_MODEL_COMMAND;
                mi.command_name = "app.act";
                memset(&top, 0, sizeof(top));
                top.kind = LNV_MENU_MODEL_SUBMENU;
                top.label_utf8 = "&File";
                top.children = &mi;
                top.child_count = 1u;
                LNV_REQUIRE(lnv_menu_model_create(ctx, &top, 1u, &mm) == LNV_OK);
                LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_BAR, &w) == LNV_OK);
                LNV_REQUIRE(lnv_node_append(ui, col, w) == LNV_OK);
                LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);
                LNV_CHECK_OK(lnv_menu_bar_set_model(ui, w, mm));
            }
            break;
        case 2: /* Standalone Menu */
            {
                LnvNode mi = {0u};
                LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);
                LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU, &pop) == LNV_OK);
                LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi) == LNV_OK);
                LNV_CHECK_OK(lnv_node_set_string(ui, mi, LNV_PROP_TEXT, "Item"));
                LNV_REQUIRE(lnv_node_append(ui, pop, mi) == LNV_OK);
            }
            break;
        case 3: /* ComboBox */
            {
                static const char *const items[2] = {"One", "Two"};
                LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMBO_BOX, &w) == LNV_OK);
                LNV_CHECK_OK(lnv_combo_box_set_items(ui, w, items, 2u));
                LNV_REQUIRE(lnv_node_append(ui, col, w) == LNV_OK);
                LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);
            }
            break;
        case 4: /* DateTimePicker */
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DATE_TIME_PICKER, &w) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, w, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
            LNV_REQUIRE(lnv_node_append(ui, col, w) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);
            break;
        case 5: /* ColorWell */
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLOR_WELL, &w) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, w, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, w, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
            LNV_REQUIRE(lnv_node_append(ui, col, w) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);
            break;
        case 6: /* FontPicker */
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_FONT_PICKER, &w) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, w, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
            LNV_REQUIRE(lnv_node_append(ui, col, w) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);
            break;
        case 7: /* ToolBar overflow menu */
            {
                static const char *const names[4] = {"tb.a", "tb.b", "tb.c", "tb.d"};
                LnvToolBarItemDesc tbi[4];
                uint32_t j;
                memset(tbi, 0, sizeof(tbi));
                for (j = 0u; j < 4u; ++j) {
                    LnvCommandDesc cdesc = lnv_command_desc_default();
                    LnvCommand cmd = {0u};
                    cdesc.name = names[j];
                    cdesc.label = "Action";
                    cdesc.execute = p5_noop_cmd_;
                    LNV_REQUIRE(lnv_ui_command_create(ui, &cdesc, &cmd) == LNV_OK);
                    tbi[j].kind = LNV_TOOLBAR_ITEM_COMMAND;
                    tbi[j].command_name = names[j];
                }
                LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &w) == LNV_OK);
                LNV_CHECK_OK(lnv_node_set_length(ui, w, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
                LNV_CHECK_OK(lnv_node_set_enum(ui, w, LNV_PROP_DISPLAY_MODE, LNV_TOOLBAR_DISPLAY_TEXT_ONLY));
                LNV_CHECK_OK(lnv_tool_bar_set_items(ui, w, tbi, 4u));
                LNV_REQUIRE(lnv_node_append(ui, col, w) == LNV_OK);
                LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);
            }
            break;
        case 8: /* CommandPalette */
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMMAND_PALETTE, &pop) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);
            break;
        case 9: /* Dialog */
            {
                LnvNode btn = {0u};
                LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DIALOG, &pop) == LNV_OK);
                LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
                LNV_REQUIRE(lnv_node_append(ui, pop, btn) == LNV_OK);
                LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);
            }
            break;
        case 10: /* TableView column visibility menu */
            {
                LnvTableColumnDesc cols[2];
                cols[0] = lnv_table_column_desc_default();
                cols[0].column_id = 1u;
                cols[0].title_utf8 = "ColA";
                cols[0].width_dip = 100.0f;
                cols[1] = lnv_table_column_desc_default();
                cols[1].column_id = 2u;
                cols[1].title_utf8 = "ColB";
                cols[1].width_dip = 100.0f;
                LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TABLE_VIEW, &w) == LNV_OK);
                LNV_CHECK_OK(lnv_node_set_length(ui, w, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
                LNV_CHECK_OK(lnv_node_set_length(ui, w, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
                LNV_CHECK_OK(lnv_table_view_set_columns(ui, w, cols, 2u));
                LNV_REQUIRE(lnv_node_append(ui, col, w) == LNV_OK);
                LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);
            }
            break;
        case 11: /* TextField context menu */
            LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);
            break;
        default: /* Tooltip */
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &w) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(ui, w, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
            LNV_CHECK_OK(lnv_node_set_length(ui, w, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
            LNV_CHECK_OK(lnv_node_set_string(ui, w, LNV_PROP_TOOL_TIP, "Tip"));
            LNV_REQUIRE(lnv_node_append(ui, col, w) == LNV_OK);
            LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);
            break;
        }

        p5_step(ui, 800.0f, 600.0f, ts);
        LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
        ts += 16 * LNV_NS_PER_MS;
        p5_step(ui, 800.0f, 600.0f, ts);
        LNV_CHECK(rec.ime_enabled);

        /* Open the popup for this control. */
        switch (kind) {
        case 0:
            {
                LnvPopupDesc pd = lnv_popup_desc_default();
                pd.content = pop;
                pd.anchor = tf;
                LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
                LNV_CHECK_OK(lnv_node_focus(ui, pop, LNV_FOCUS_PROGRAM));
            }
            break;
        case 1:
            p5_key_(ui, (LnvKey)'f', LNV_MOD_ALT, &ts);
            break;
        case 2:
            LNV_CHECK_OK(lnv_menu_open(ui, pop, tf, LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)));
            break;
        case 3:
            LNV_CHECK_OK(lnv_combo_box_set_open(ui, w, true));
            break;
        case 4:
            {
                LnvRect b = lnv_node_window_bounds(ui, w);
                p5_click_xy_(ui, b.x + b.w - 8.0f, b.y + b.h * 0.5f, LNV_BUTTON_LEFT, &ts);
            }
            break;
        case 5:
            {
                LnvRect b = lnv_node_window_bounds(ui, w);
                p5_click_xy_(ui, b.x + b.w * 0.5f, b.y + b.h * 0.5f, LNV_BUTTON_LEFT, &ts);
            }
            break;
        case 6:
            {
                LnvNode cb = lnv_node_first_child(ui, w);
                LNV_CHECK_OK(lnv_combo_box_set_open(ui, cb, true));
            }
            break;
        case 7:
            {
                LnvRect b = lnv_node_window_bounds(ui, w);
                p5_click_xy_(ui, b.x + b.w - 8.0f, b.y + b.h * 0.5f, LNV_BUTTON_LEFT, &ts);
            }
            break;
        case 8:
            LNV_CHECK_OK(lnv_command_palette_open(ui, pop, LNV_VIEWPORT_MAIN, NULL));
            break;
        case 9:
            LNV_CHECK_OK(lnv_dialog_open(ui, pop, tf));
            break;
        case 10:
            {
                LnvRect b = lnv_node_window_bounds(ui, w);
                p5_click_xy_(ui, b.x + 20.0f, b.y + 10.0f, LNV_BUTTON_RIGHT, &ts);
            }
            break;
        case 11:
            {
                LnvRect b = lnv_node_window_bounds(ui, tf);
                p5_click_xy_(ui, b.x + 20.0f, b.y + 10.0f, LNV_BUTTON_RIGHT, &ts);
            }
            break;
        default:
            {
                LnvRect b = lnv_node_window_bounds(ui, w);
                LnvEvent ev = p5_ptr_ev(LNV_EVENT_POINTER_MOVE, 1u, b.x + 10.0f, b.y + 10.0f, ++ts);
                LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
                p5_step(ui, 800.0f, 600.0f, ts);
                ts += 1200 * LNV_NS_PER_MS;
            }
            break;
        }
        ts += 16 * LNV_NS_PER_MS;
        p5_step(ui, 800.0f, 600.0f, ts);
        LNV_CHECK(ui->popups.count > 0u);

        fg_before = rec.focus_gained;
        ime_before = rec.ime_enable_calls;
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(rec.focus_gained, fg_before);
        LNV_CHECK_EQ_U64(rec.ime_enable_calls, ime_before);
        LNV_CHECK(!rec.ime_enabled);

        if (mm != NULL) lnv_menu_model_destroy(mm);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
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
    ca = lnv_allocator_init();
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
                NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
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

/* [10#15] LnvStore must preserve LNV_PAINT_CONIC_GRADIENT angle across set/get. */
static void test_qa_store_conic_gradient_angle(void)
{
    LnvContext *ctx = NULL;
    LnvStore *st = NULL;
    LnvGradientStop stops[2] = {
        {0.0f, lnv_color8(255u, 0u, 0u, 255u)},
        {1.0f, lnv_color8(0u, 0u, 255u, 255u)},
    };
    LnvValue v, out;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);

    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush.kind = LNV_PAINT_CONIC_GRADIENT;
    v.u.brush.p0 = lnv_vec2(32.0f, 32.0f);
    v.u.brush.angle = 1.57f;
    v.u.brush.stops = stops;
    v.u.brush.stop_count = 2u;
    v.u.brush.spread = LNV_GRADIENT_PAD;

    LNV_CHECK_OK(lnv_store_set(st, "bg.conic", &v));
    memset(&out, 0, sizeof(out));
    LNV_CHECK_OK(lnv_store_get(st, "bg.conic", &out));
    LNV_CHECK_EQ_INT(out.type, LNV_VALUE_BRUSH);
    LNV_CHECK_EQ_U64(out.u.brush.kind, LNV_PAINT_CONIC_GRADIENT);
    LNV_CHECK(fabsf(out.u.brush.angle - 1.57f) < 1e-5f);

    lnv_store_destroy(st);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static bool qa_readback_rgba_(LnvGpuDevice *dev, LnvGpuTexture tex, uint32_t w, uint32_t h,
                              uint32_t pitch, unsigned char *out_rgba)
{
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LnvResult r;

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * (uint64_t)h;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    if (lnv_gpu_buffer_create(dev, &bd, NULL, &rb) != LNV_OK) return false;

    r = lnv_gpu_begin_frame(dev, NULL);
    if (r == LNV_OK) r = lnv_gpu_acquire_command_buffer(dev, &cmd);
    if (r == LNV_OK) {
        memset(&reg, 0, sizeof(reg));
        reg.width = w;
        reg.height = h;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, rb, 0u, pitch);
        r = lnv_gpu_submit(dev, cmd);
    }
    if (r == LNV_OK) r = lnv_gpu_end_frame(dev);
    if (r == LNV_OK) r = lnv_gpu_wait_idle(dev);
    if (r == LNV_OK) r = lnv_gpu_buffer_read(dev, rb, 0u, out_rgba, (uint64_t)pitch * (uint64_t)h);
    lnv_gpu_buffer_destroy(dev, rb);
    return r == LNV_OK;
}

/* [10#15] ui_draw must forward LNV_PAINT_CONIC_GRADIENT angle into LnvPaint so rotating angle by PI
   visibly rotates the rendered conical gradient. */
static void test_qa_draw_conic_gradient_angle(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTexture tex = {0};
    LnvUi *ui = NULL;
    LnvNode box;
    LnvGradientStop stops[2] = {
        {0.0f, lnv_color8(255u, 0u, 0u, 255u)},
        {1.0f, lnv_color8(0u, 0u, 255u, 255u)},
    };
    LnvValue brush;
    unsigned char px0[64u * 256u];
    unsigned char px1[64u * 256u];
    LnvGpuTextureDesc td;
    LnvUiDesc ud;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = LNV_GPU_BACKEND_AUTO;
    if (lnv_gpu_device_create(ctx, &gd, &dev) != LNV_OK || lnv_render2d_create(dev, NULL, &r2d) != LNV_OK) {
        if (r2d != NULL) lnv_render2d_destroy(r2d);
        if (dev != NULL) lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        return;
    }

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 64u;
    td.height = 64u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

    ud = lnv_ui_desc_default();
    ud.render2d = r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, box, LNV_PROP_WIDTH, lnv_length_dp(64.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, box, LNV_PROP_HEIGHT, lnv_length_dp(64.0f)));

    memset(&brush, 0, sizeof(brush));
    brush.type = LNV_VALUE_BRUSH;
    brush.u.brush.kind = LNV_PAINT_CONIC_GRADIENT;
    brush.u.brush.p0 = lnv_vec2(32.0f, 32.0f);
    brush.u.brush.stops = stops;
    brush.u.brush.stop_count = 2u;
    brush.u.brush.spread = LNV_GRADIENT_PAD;

    /* Pass 1: angle = 0.0f */
    brush.u.brush.angle = 0.0f;
    LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_BACKGROUND, &brush));
    p5_step(ui, 64.0f, 64.0f, 10 * LNV_NS_PER_MS);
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
    LNV_REQUIRE(qa_readback_rgba_(dev, tex, 64u, 64u, 256u, px0));

    /* Pass 2: angle = PI (rotates gradient by 180 degrees) */
    brush.u.brush.angle = 3.14159265f;
    LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_BACKGROUND, &brush));
    p5_step(ui, 64.0f, 64.0f, 20 * LNV_NS_PER_MS);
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
    LNV_REQUIRE(qa_readback_rgba_(dev, tex, 64u, 64u, 256u, px1));

    /* Sample at (52, 34) (just clockwise from +x): angle=0 is near red (stop 0), angle=PI is near purple/blue (stop ~0.5). */
    {
        const unsigned char *c0 = &px0[34u * 256u + 52u * 4u];
        const unsigned char *c1 = &px1[34u * 256u + 52u * 4u];
        int dr = (int)c0[0] - (int)c1[0];
        int db = (int)c0[2] - (int)c1[2];
        if (dr < 0) dr = -dr;
        if (db < 0) db = -db;
        LNV_CHECK(dr > 40 || db > 40);
    }

    lnv_ui_destroy(ui);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static bool g_draw_z_oom_ = false;
static void *dz_oom_alloc_(void *user, size_t size, size_t align)
{
    const LnvAllocator *d = (const LnvAllocator *)user;
    return (g_draw_z_oom_ && size >= 1024u) ? NULL : d->alloc(d->user, size, align);
}
static void *dz_oom_realloc_(void *user, void *p, size_t o, size_t n, size_t align)
{
    const LnvAllocator *d = (const LnvAllocator *)user;
    return (g_draw_z_oom_ && n > o && n >= 1024u) ? NULL : d->realloc(d->user, p, o, n, align);
}
static void dz_oom_free_(void *user, void *p, size_t size, size_t align)
{
    const LnvAllocator *d = (const LnvAllocator *)user;
    d->free(d->user, p, size, align);
}

static void test_draw_zorder_oom_fallback(void)
{
    LnvAllocator a;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuTextureDesc td;
    LnvGpuTexture tex = {0u};
    LnvUiDesc ud;
    LnvUi *ui = NULL;
    LnvNode ab = {0u}, child0 = {0u}, child = {0u};
    LnvValue bg;
    unsigned char px[64u * 64u * 4u];
    uint32_t i;

    memset(&a, 0, sizeof(a));
    a.size = (uint32_t)sizeof(a);
    a.alloc = dz_oom_alloc_;
    a.realloc = dz_oom_realloc_;
    a.free = dz_oom_free_;
    a.user = (void *)(uintptr_t)lnv_default_allocator();
    cd.allocator = &a;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    gd.backend = LNV_GPU_BACKEND_AUTO;
    if (lnv_gpu_device_create(ctx, &gd, &dev) != LNV_OK || lnv_render2d_create(dev, NULL, &r2d) != LNV_OK) {
        if (r2d != NULL) lnv_render2d_destroy(r2d);
        if (dev != NULL) lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        return;
    }

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 64u;
    td.height = 64u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

    ud = lnv_ui_desc_default();
    ud.render2d = r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &ab) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), ab));

    memset(&bg, 0, sizeof(bg));
    bg.type = LNV_VALUE_BRUSH;
    bg.u.brush.kind = LNV_PAINT_SOLID;
    bg.u.brush.color = lnv_color8(255u, 255u, 255u, 255u);
    for (i = 0u; i < 200u; ++i) {
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &child) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, child, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, child, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
        if (i == 0u) {
            child0 = child;
            bg.u.brush.color = lnv_color8(220u, 20u, 20u, 255u);
            LNV_CHECK_OK(lnv_node_set(ui, child, LNV_PROP_BACKGROUND, &bg));
            bg.u.brush.color = lnv_color8(255u, 255u, 255u, 255u);
        } else {
            LNV_CHECK_OK(lnv_node_set(ui, child, LNV_PROP_BACKGROUND, &bg));
        }
        LNV_CHECK_OK(lnv_node_append(ui, ab, child));
    }
    /* Warm up Render2D display list capacity with zIndex=0 so the only >=1024B alloc next frame is z-order scratch. */
    p5_step(ui, 64.0f, 64.0f, 10 * LNV_NS_PER_MS);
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
    LNV_CHECK_OK(lnv_node_set_int(ui, child0, LNV_PROP_Z_INDEX, 1));
    p5_step(ui, 64.0f, 64.0f, 20 * LNV_NS_PER_MS);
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
        g_draw_z_oom_ = true;
        LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
        g_draw_z_oom_ = false;
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
    }
    LNV_REQUIRE(qa_readback_rgba_(dev, tex, 64u, 64u, 256u, px));
    {
        const unsigned char *c = &px[10u * 256u + 10u * 4u];
        LNV_CHECK(c[0] > 180u && c[1] < 80u && c[2] < 80u);
    }

    lnv_ui_destroy(ui);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void p5_count_ev_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    (*(uint32_t *)user)++;
}

static void p5_push_key_(LnvUi *ui, LnvKey key, LnvKeyMods mods, int64_t ts)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = ts;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

/* Disabling a control (or an ancestor) while its popup is open must close the popup immediately
 * just like an outside click: previewed values commit once, ComboBox does not pick highlighted
 * rows, and later Escape / outside clicks emit no further events (KI-1296). */
static void test_popup_disable_closes_open_popups(void)
{
    int mode;
    for (mode = 0; mode < 2; ++mode) { /* 0: disable control itself, 1: disable ancestor container */
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvNode wrap = {0u};
        int64_t ts = 10 * LNV_NS_PER_MS;

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_widget_date_time_picker(ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_widget_color_well(ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_widget_font_picker(ui) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &wrap) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), wrap));

        /* 1. DateTimePicker (parts=dateTime): preview a change, disable -> closes & commits once, Escape does nothing. */
        {
            LnvNode dtp = {0u};
            uint32_t changes = 0u, commits = 0u;
            LnvValue v;
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DATE_TIME_PICKER, &dtp) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(ui, wrap, dtp));
            LNV_CHECK_OK(lnv_node_set_enum(ui, dtp, LNV_PROP_PARTS, LNV_PROP_PARTS_DATE_TIME));
            LNV_CHECK_OK(lnv_node_set_string(ui, dtp, LNV_PROP_DATE_TIME, "2026-06-15T10:00"));
            LNV_CHECK_OK(lnv_node_on(ui, dtp, LNV_UI_EVENT_CHANGE, 0u, p5_count_ev_, &changes, NULL));
            LNV_CHECK_OK(lnv_node_on(ui, dtp, LNV_UI_EVENT_VALUE_COMMITTED, 0u, p5_count_ev_, &commits, NULL));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);

            LNV_CHECK_OK(lnv_node_set_bool(ui, dtp, LNV_PROP_OPEN, true));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            p5_push_key_(ui, LNV_KEY_RIGHT, 0u, ts += 16 * LNV_NS_PER_MS);
            p5_push_key_(ui, LNV_KEY_RETURN, 0u, ts += 16 * LNV_NS_PER_MS);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            LNV_CHECK_EQ_U64(changes, 1u);
            LNV_CHECK_EQ_U64(commits, 0u);

            LNV_CHECK_OK(lnv_node_set_bool(ui, mode == 0 ? dtp : wrap, LNV_PROP_ENABLED, false));
            LNV_CHECK_OK(lnv_node_get(ui, dtp, LNV_PROP_OPEN, &v));
            LNV_CHECK(!v.u.b);
            LNV_CHECK_EQ_U64(commits, 1u);

            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            p5_push_key_(ui, LNV_KEY_ESCAPE, 0u, ts += 16 * LNV_NS_PER_MS);
            {
                LnvEvent pev = p5_ptr_ev(LNV_EVENT_POINTER_DOWN, 1u, 780.0f, 580.0f, ts += 16 * LNV_NS_PER_MS);
                LNV_CHECK_OK(lnv_ui_push_event(ui, &pev));
            }
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            LNV_CHECK_OK(lnv_node_get(ui, dtp, LNV_PROP_DATE_TIME, &v));
            LNV_CHECK(v.type == LNV_VALUE_STRING && strcmp(v.u.str.ptr, "2026-06-16T10:00") == 0);
            LNV_CHECK_EQ_U64(changes, 1u);
            LNV_CHECK_EQ_U64(commits, 1u);

            LNV_CHECK_OK(lnv_node_set_bool(ui, wrap, LNV_PROP_ENABLED, true));
            lnv_node_destroy(ui, dtp);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
        }

        /* 2. ColorWell: preview a color change, disable -> closes & commits once, Escape does not revert. */
        {
            LnvNode well = {0u};
            uint32_t changes = 0u, commits = 0u;
            LnvValue v, previewed;
            LnvColor8 red = lnv_color8(255u, 0u, 0u, 255u);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLOR_WELL, &well) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(ui, wrap, well));
            v = lnv_value_color(red);
            LNV_CHECK_OK(lnv_node_set(ui, well, LNV_PROP_COLOR, &v));
            LNV_CHECK_OK(lnv_node_on(ui, well, LNV_UI_EVENT_CHANGE, 0u, p5_count_ev_, &changes, NULL));
            LNV_CHECK_OK(lnv_node_on(ui, well, LNV_UI_EVENT_VALUE_COMMITTED, 0u, p5_count_ev_, &commits, NULL));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);

            LNV_CHECK_OK(lnv_node_set_bool(ui, well, LNV_PROP_OPEN, true));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            p5_push_key_(ui, LNV_KEY_LEFT, 0u, ts += 16 * LNV_NS_PER_MS);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            LNV_CHECK_EQ_U64(changes, 1u);
            LNV_CHECK_EQ_U64(commits, 0u);
            LNV_CHECK_OK(lnv_node_get(ui, well, LNV_PROP_COLOR, &previewed));

            LNV_CHECK_OK(lnv_node_set_bool(ui, mode == 0 ? well : wrap, LNV_PROP_ENABLED, false));
            LNV_CHECK_OK(lnv_node_get(ui, well, LNV_PROP_OPEN, &v));
            LNV_CHECK(!v.u.b);
            LNV_CHECK_EQ_U64(commits, 1u);

            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            p5_push_key_(ui, LNV_KEY_ESCAPE, 0u, ts += 16 * LNV_NS_PER_MS);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            LNV_CHECK_OK(lnv_node_get(ui, well, LNV_PROP_COLOR, &v));
            LNV_CHECK_EQ_U64(v.u.color.r, previewed.u.color.r);
            LNV_CHECK_EQ_U64(v.u.color.g, previewed.u.color.g);
            LNV_CHECK_EQ_U64(v.u.color.b, previewed.u.color.b);
            LNV_CHECK_EQ_U64(changes, 1u);
            LNV_CHECK_EQ_U64(commits, 1u);

            LNV_CHECK_OK(lnv_node_set_bool(ui, wrap, LNV_PROP_ENABLED, true));
            lnv_node_destroy(ui, well);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
        }

        /* 3. Read-only ComboBox: open, highlight next row, disable -> closes without selecting highlighted item. */
        {
            static const char *const items[3] = {"One", "Two", "Three"};
            LnvNode cb = {0u};
            uint32_t changes = 0u, sel_changes = 0u;
            LnvValue v;
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(ui, wrap, cb));
            LNV_CHECK_OK(lnv_combo_box_set_items(ui, cb, items, 3u));
            LNV_CHECK_OK(lnv_node_set_int(ui, cb, LNV_PROP_SELECTED_INDEX, 0));
            LNV_CHECK_OK(lnv_node_on(ui, cb, LNV_UI_EVENT_CHANGE, 0u, p5_count_ev_, &changes, NULL));
            LNV_CHECK_OK(lnv_node_on(ui, cb, LNV_UI_EVENT_SELECTION_CHANGE, 0u, p5_count_ev_, &sel_changes, NULL));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);

            LNV_CHECK_OK(lnv_node_focus(ui, cb, LNV_FOCUS_TAB));
            LNV_CHECK_OK(lnv_node_set_bool(ui, cb, LNV_PROP_OPEN, true));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            p5_push_key_(ui, LNV_KEY_DOWN, 0u, ts += 16 * LNV_NS_PER_MS);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);

            LNV_CHECK_OK(lnv_node_set_bool(ui, mode == 0 ? cb : wrap, LNV_PROP_ENABLED, false));
            LNV_CHECK_OK(lnv_node_get(ui, cb, LNV_PROP_OPEN, &v));
            LNV_CHECK(!v.u.b);
            LNV_CHECK_OK(lnv_node_get(ui, cb, LNV_PROP_SELECTED_INDEX, &v));
            LNV_CHECK_EQ_INT((int)v.u.i, 0);

            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            p5_push_key_(ui, LNV_KEY_ESCAPE, 0u, ts += 16 * LNV_NS_PER_MS);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            LNV_CHECK_OK(lnv_node_get(ui, cb, LNV_PROP_SELECTED_INDEX, &v));
            LNV_CHECK_EQ_INT((int)v.u.i, 0);
            LNV_CHECK_EQ_U64(changes, 0u);
            LNV_CHECK_EQ_U64(sel_changes, 0u);

            LNV_CHECK_OK(lnv_node_set_bool(ui, wrap, LNV_PROP_ENABLED, true));
            lnv_node_destroy(ui, cb);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
        }

        /* 4. FontPicker: disable self or ancestor -> closes its internal ComboBox popup immediately. */
        {
            LnvNode fp = {0u};
            LnvValue v;
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_FONT_PICKER, &fp) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(ui, wrap, fp));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);

            LNV_CHECK_OK(lnv_node_set_bool(ui, fp, LNV_PROP_OPEN, true));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            LNV_CHECK_OK(lnv_node_get(ui, fp, LNV_PROP_OPEN, &v));
            LNV_CHECK(v.u.b);

            LNV_CHECK_OK(lnv_node_set_bool(ui, mode == 0 ? fp : wrap, LNV_PROP_ENABLED, false));
            LNV_CHECK_OK(lnv_node_get(ui, fp, LNV_PROP_OPEN, &v));
            LNV_CHECK(!v.u.b);

            LNV_CHECK_OK(lnv_node_set_bool(ui, wrap, LNV_PROP_ENABLED, true));
            lnv_node_destroy(ui, fp);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
        }

        /* 5. Menu button: disable button or ancestor -> closes menu anchored to it immediately. */
        {
            LnvNode btn = {0u}, menu = {0u}, mi = {0u};
            uint32_t closed = 0u;
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(ui, wrap, btn));
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU, &menu) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_string(ui, mi, LNV_PROP_TEXT, "Action"));
            LNV_CHECK_OK(lnv_node_append(ui, menu, mi));
            LNV_CHECK_OK(lnv_node_on(ui, menu, LNV_UI_EVENT_POPUP_CLOSED, 0u, p5_count_ev_, &closed, NULL));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);

            LNV_CHECK_OK(lnv_menu_open(ui, menu, btn, LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)));
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
            LNV_CHECK_EQ_U64(closed, 0u);

            LNV_CHECK_OK(lnv_node_set_bool(ui, mode == 0 ? btn : wrap, LNV_PROP_ENABLED, false));
            LNV_CHECK_EQ_U64(closed, 1u);

            LNV_CHECK_OK(lnv_node_set_bool(ui, wrap, LNV_PROP_ENABLED, true));
            lnv_node_destroy(ui, menu);
            lnv_node_destroy(ui, btn);
            p5_step(ui, 800.0f, 600.0f, ts += 16 * LNV_NS_PER_MS);
        }

        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

/* ==== Random Differential Test for RFC-0011 §9 Two-Way Binding Rules ========================= */

typedef struct RbSub_ {
    bool alive;
    uint64_t token;
    int path_idx;
    LnvModelChangedFn fn;
    void *user;
} RbSub_;

enum {
    RB_SET_OK = 0,
    RB_SET_REJECT_ERR = 1,
    RB_SET_REJECT_SILENT_NOTIFY = 2,
    RB_SET_MODIFY_NOTIFY = 3,
    RB_SET_OOM = 4
};

typedef struct RandBindModel_ {
    LnvModel base;
    LnvUi *ui;
    int32_t vals[4];
    uint32_t set_calls[4];
    uint32_t notify_calls[4];
    int next_set_mode;
    bool fail_get;
    RbSub_ subs[64];
    uint64_t next_token;
} RandBindModel_;

static int rb_path_idx_(const char *path)
{
    if (path == NULL) return -1;
    if (strcmp(path, "p0") == 0) return 0;
    if (strcmp(path, "p1") == 0) return 1;
    if (strcmp(path, "p2") == 0) return 2;
    if (strcmp(path, "p3") == 0) return 3;
    if (strcmp(path, "bad_err") == 0) return 4;
    if (strcmp(path, "bad_type") == 0) return 5;
    return -1;
}

static void rb_notify_(RandBindModel_ *m, int pi, const char *path)
{
    uint64_t toks[64];
    uint32_t n = 0u, i, j;
    m->notify_calls[pi]++;
    for (i = 0u; i < 64u; ++i) {
        if (m->subs[i].alive && m->subs[i].path_idx == pi) toks[n++] = m->subs[i].token;
    }
    for (i = 0u; i < n; ++i) {
        for (j = 0u; j < 64u; ++j) {
            if (m->subs[j].alive && m->subs[j].token == toks[i]) {
                LnvModelChangedFn fn = m->subs[j].fn;
                void *u = m->subs[j].user;
                fn(u, path);
                break;
            }
        }
    }
}

static LnvResult rb_get_(LnvModel *model, const char *path, LnvValue *out_value)
{
    RandBindModel_ *m = (RandBindModel_ *)model;
    int pi = rb_path_idx_(path);
    memset(out_value, 0, sizeof(*out_value));
    if (pi == 4 || m->fail_get) return LNV_ERR_IO;
    if (pi == 5) {
        out_value->type = LNV_VALUE_BOOL;
        out_value->u.b = true;
        return LNV_OK;
    }
    if (pi < 0 || pi >= 4) return LNV_ERR_NOT_FOUND;
    out_value->type = LNV_VALUE_INT32;
    out_value->u.i = m->vals[pi];
    return LNV_OK;
}

static LnvResult rb_set_(LnvModel *model, const char *path, const LnvValue *value)
{
    RandBindModel_ *m = (RandBindModel_ *)model;
    int pi = rb_path_idx_(path);
    int mode = m->next_set_mode;
    if (pi < 0 || pi >= 4 || value == NULL || value->type != LNV_VALUE_INT32) return LNV_ERR_INVALID_ARGUMENT;
    m->set_calls[pi]++;
    if (mode == RB_SET_OOM) return LNV_ERR_OUT_OF_MEMORY;
    if (mode == RB_SET_REJECT_ERR) return LNV_ERR_UNSUPPORTED;
    if (mode == RB_SET_REJECT_SILENT_NOTIFY) {
        rb_notify_(m, pi, path);
        return LNV_OK;
    }
    if (mode == RB_SET_MODIFY_NOTIFY) {
        int32_t v = value->u.i;
        m->vals[pi] = (v < 50) ? (v + 1) : (v - 1);
        rb_notify_(m, pi, path);
        return LNV_OK;
    }
    m->vals[pi] = value->u.i;
    rb_notify_(m, pi, path);
    return LNV_OK;
}

static LnvResult rb_sub_(LnvModel *model, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token)
{
    RandBindModel_ *m = (RandBindModel_ *)model;
    int pi = rb_path_idx_(path);
    uint32_t i;
    if (pi < 0) return LNV_ERR_INVALID_ARGUMENT;
    for (i = 0u; i < 64u; ++i) {
        if (!m->subs[i].alive) {
            m->subs[i].alive = true;
            m->subs[i].token = ++m->next_token;
            m->subs[i].path_idx = pi;
            m->subs[i].fn = fn;
            m->subs[i].user = user;
            *out_token = m->subs[i].token;
            return LNV_OK;
        }
    }
    return LNV_ERR_LIMIT_EXCEEDED;
}

static void rb_unsub_(LnvModel *model, uint64_t token)
{
    RandBindModel_ *m = (RandBindModel_ *)model;
    uint32_t i;
    for (i = 0u; i < 64u; ++i) {
        if (m->subs[i].alive && m->subs[i].token == token) {
            m->subs[i].alive = false;
            return;
        }
    }
}

static const LnvModelVtbl rb_model_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl), rb_get_, rb_set_, rb_sub_, rb_unsub_
};

static LnvPropId rb_prop_a_ = 0u;
static LnvPropId rb_prop_b_ = 0u;

static void rb_widget_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    if (prop == rb_prop_a_) {
        int32_t cur = lnv_node_get_int(self->ui, self->node, rb_prop_a_);
        int32_t cl = cur < 0 ? 0 : (cur > 50 ? 50 : cur);
        if (cl != cur) {
            (void)lnv_node_set_int(self->ui, self->node, rb_prop_a_, cl);
            return;
        }
        if (cl == 0 && lnv_node_get_int(self->ui, self->node, rb_prop_b_) != 0) {
            (void)lnv_node_set_int(self->ui, self->node, rb_prop_b_, 0);
        }
    }
}

static const LnvWidgetCallbacks *rb_widget_cbs_(void)
{
    static LnvWidgetCallbacks cb;
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.property_changed = rb_widget_prop_changed_;
    return &cb;
}

/* KI-361 (RFC-0011 §9 Rule 5): failed rebind (get error, type mismatch, invalid value, or ONE_TIME failure)
 * must keep the previous binding and property intact; successful rebind must detach old BEFORE writing new. */
static void test_binding_rebind_preserves_old_on_failure(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassId wid = 0u;
    LnvNode box;
    RandBindModel_ m_old, m_new;
    LnvPropertyDesc pdesc;
    LnvWidgetClassDesc wdesc;
    LnvPropId prop_id = 0u;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvSubscription sub;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    memset(&pdesc, 0, sizeof(pdesc));
    pdesc.name = "rebindVal";
    pdesc.type = LNV_VALUE_INT32;
    pdesc.flags = LNV_PROP_BINDABLE;
    pdesc.default_value.type = LNV_VALUE_INT32;
    pdesc.default_value.u.i = 1;
    pdesc.min_value = 0.0f;
    pdesc.max_value = 100.0f;
    memset(&wdesc, 0, sizeof(wdesc));
    wdesc.size = (uint32_t)sizeof(wdesc);
    wdesc.name = "RebindBox361";
    wdesc.properties = &pdesc;
    wdesc.property_count = 1u;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wdesc, &wid) == LNV_OK);
    LNV_REQUIRE(lnv_ui_find_property(ui, "rebindVal", &prop_id) == LNV_OK);

    box.id = 0u;
    LNV_REQUIRE(lnv_node_create(ui, wid, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), box));

    memset(&m_old, 0, sizeof(m_old));
    m_old.base.vtbl = &rb_model_vtbl_;
    m_old.vals[0] = 42;
    memset(&m_new, 0, sizeof(m_new));
    m_new.base.vtbl = &rb_model_vtbl_;
    m_new.vals[0] = 77;
    m_new.vals[1] = 250; /* out of [0,100] range */

    bd.model = &m_old.base;
    bd.path = "p0";
    bd.mode = LNV_BINDING_TWO_WAY;
    sub.id = 0u;
    LNV_CHECK_OK(lnv_node_bind(ui, box, prop_id, &bd, &sub));
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, prop_id), 42);

    /* 1. Rebind to model whose get() fails -> old binding and value stay intact. */
    bd.model = &m_new.base;
    bd.path = "bad_err";
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_EQ_INT(lnv_node_bind(ui, box, prop_id, &bd, NULL), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, prop_id), 42);

    /* 2. Rebind to model whose get() returns wrong type -> old binding stays intact. */
    bd.path = "bad_type";
    bd.mode = LNV_BINDING_ONE_WAY;
    LNV_CHECK_EQ_INT(lnv_node_bind(ui, box, prop_id, &bd, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, prop_id), 42);

    /* 3. Rebind to model whose get() returns out-of-range value -> old binding stays intact. */
    bd.path = "p1";
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_EQ_INT(lnv_node_bind(ui, box, prop_id, &bd, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, prop_id), 42);

    /* 4. ONE_TIME rebind failure -> old binding stays intact. */
    bd.path = "bad_err";
    bd.mode = LNV_BINDING_ONE_TIME;
    LNV_CHECK_EQ_INT(lnv_node_bind(ui, box, prop_id, &bd, NULL), LNV_ERR_IO);
    bd.path = "bad_type";
    LNV_CHECK_EQ_INT(lnv_node_bind(ui, box, prop_id, &bd, NULL), LNV_ERR_INVALID_ARGUMENT);

    /* Confirm old binding is still live and delivers updates! */
    m_old.vals[0] = 55;
    rb_notify_(&m_old, 0, "p0");
    p5_step(ui, 100.0f, 100.0f, 16000000LL);
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, prop_id), 55);

    /* 5. Valid rebind: old model detached BEFORE new value written (0 set calls on m_old). */
    bd.model = &m_new.base;
    bd.path = "p0";
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(ui, box, prop_id, &bd, &sub));
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, prop_id), 77);
    LNV_CHECK_EQ_U64(m_old.set_calls[0], 0u);
    LNV_CHECK_EQ_INT(m_old.vals[0], 55);

    /* 6. Valid ONE_TIME rebind: old TWO_WAY binding detached BEFORE writing, then follows neither. */
    m_old.vals[0] = 88;
    bd.model = &m_old.base;
    bd.path = "p0";
    bd.mode = LNV_BINDING_ONE_TIME;
    LNV_CHECK_OK(lnv_node_bind(ui, box, prop_id, &bd, NULL));
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, prop_id), 88);
    LNV_CHECK_EQ_U64(m_new.set_calls[0], 0u);
    LNV_CHECK_EQ_INT(m_new.vals[0], 77);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* KI-363 (RFC-0011 §9 Rule 1): two-way write-back must send the property's current value after
 * property_changed (e.g. clamped by the widget), not the raw incoming argument, and only once. */
static void test_binding_write_back_uses_clamped_value(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvWidgetClassId wid = 0u;
    LnvNode box, slider;
    RandBindModel_ m;
    LnvPropertyDesc pdescs[2];
    LnvWidgetClassDesc wdesc;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

    memset(pdescs, 0, sizeof(pdescs));
    pdescs[0].name = "rbValA";
    pdescs[0].type = LNV_VALUE_INT32;
    pdescs[0].flags = LNV_PROP_BINDABLE;
    pdescs[0].default_value.type = LNV_VALUE_INT32;
    pdescs[0].default_value.u.i = 10;
    pdescs[0].min_value = -100.0f;
    pdescs[0].max_value = 200.0f;
    pdescs[1].name = "rbValB";
    pdescs[1].type = LNV_VALUE_INT32;
    pdescs[1].flags = LNV_PROP_BINDABLE;
    pdescs[1].default_value.type = LNV_VALUE_INT32;
    pdescs[1].default_value.u.i = 10;
    pdescs[1].min_value = -100.0f;
    pdescs[1].max_value = 200.0f;
    memset(&wdesc, 0, sizeof(wdesc));
    wdesc.size = (uint32_t)sizeof(wdesc);
    wdesc.name = "ClampBox363";
    wdesc.properties = pdescs;
    wdesc.property_count = 2u;
    wdesc.callbacks = rb_widget_cbs_();
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wdesc, &wid) == LNV_OK);
    LNV_REQUIRE(lnv_ui_find_property(ui, "rbValA", &rb_prop_a_) == LNV_OK);
    LNV_REQUIRE(lnv_ui_find_property(ui, "rbValB", &rb_prop_b_) == LNV_OK);

    box.id = 0u;
    LNV_REQUIRE(lnv_node_create(ui, wid, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), box));
    memset(&m, 0, sizeof(m));
    m.base.vtbl = &rb_model_vtbl_;
    m.vals[0] = 10;

    bd.model = &m.base;
    bd.path = "p0";
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(ui, box, rb_prop_a_, &bd, NULL));

    LNV_CHECK_OK(lnv_node_set_int(ui, box, rb_prop_a_, 75));
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, rb_prop_a_), 50);
    LNV_CHECK_EQ_INT(m.vals[0], 50);
    LNV_CHECK_EQ_U64(m.set_calls[0], 1u);

    /* Built-in SpinBox with min=0, max=0.5: setting 0.9 clamps to 0.5 and writes 0.5 to store. */
    slider.id = 0u;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SPIN_BOX, &slider) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), slider));
    LNV_CHECK_OK(lnv_node_set_float(ui, slider, LNV_PROP_MIN, 0.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, slider, LNV_PROP_MAX, 0.5f));
    v = p5_val_f32(0.2f);
    LNV_CHECK_OK(lnv_store_set(st, "v", &v));
    bd.model = lnv_store_model(st);
    bd.path = "v";
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(ui, slider, LNV_PROP_VALUE, &bd, NULL));

    LNV_CHECK_OK(lnv_node_set_float(ui, slider, LNV_PROP_VALUE, 0.9f));
    LNV_CHECK_NEAR(lnv_node_get_float(ui, slider, LNV_PROP_VALUE), 0.5f, 1e-5f);
    LNV_CHECK_OK(lnv_store_get(st, "v", &v));
    LNV_CHECK_NEAR(v.u.f, 0.5f, 1e-5f);

    lnv_ui_destroy(ui);
    lnv_store_destroy(st);
    lnv_context_destroy(ctx);
}

/* KI-2002 (RFC-0011 §9 Rule 4): when update applies a model value and the widget updates another
 * property whose binding also has a pending model value, do not write back and clobber the pending value;
 * user/local writes outside update are not suppressed. */
static void test_binding_pending_model_value_not_overwritten_during_flush(void)
{
    static const char *const k_items[2] = {"Alpha", "Beta"};
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvNode cb;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

    cb.id = 0u;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COMBO_BOX, &cb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), cb));
    LNV_CHECK_OK(lnv_combo_box_set_items(ui, cb, k_items, 2u));
    LNV_CHECK_OK(lnv_node_set_bool(ui, cb, LNV_PROP_EDITABLE, true));

    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_INT32;
    v.u.i = 1;
    LNV_CHECK_OK(lnv_store_set(st, "i", &v));
    v = p5_val_str("Beta");
    LNV_CHECK_OK(lnv_store_set(st, "t", &v));

    bd.model = lnv_store_model(st);
    bd.mode = LNV_BINDING_TWO_WAY;
    bd.path = "i";
    LNV_CHECK_OK(lnv_node_bind(ui, cb, LNV_PROP_SELECTED_INDEX, &bd, NULL));
    bd.path = "t";
    LNV_CHECK_OK(lnv_node_bind(ui, cb, LNV_PROP_TEXT, &bd, NULL));
    p5_step(ui, 300.0f, 100.0f, 16000000LL);
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, cb, LNV_PROP_SELECTED_INDEX), 1);
    LNV_CHECK(strcmp(lnv_node_get_string(ui, cb, LNV_PROP_TEXT, NULL), "Beta") == 0);

    /* Exact KI-2002 order: model sets selectedIndex=-1 FIRST, then text="free", then update. */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_INT32;
    v.u.i = -1;
    LNV_CHECK_OK(lnv_store_set(st, "i", &v));
    v = p5_val_str("free");
    LNV_CHECK_OK(lnv_store_set(st, "t", &v));
    p5_step(ui, 300.0f, 100.0f, 32000000LL);

    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, cb, LNV_PROP_SELECTED_INDEX), -1);
    LNV_CHECK(strcmp(lnv_node_get_string(ui, cb, LNV_PROP_TEXT, NULL), "free") == 0);
    LNV_CHECK_OK(lnv_store_get(st, "t", &v));
    LNV_CHECK(strcmp(v.u.str.ptr, "free") == 0);

    /* Outside update: local write still writes back even if model had a pending change. */
    v = p5_val_str("pending");
    LNV_CHECK_OK(lnv_store_set(st, "t", &v));
    LNV_CHECK_OK(lnv_node_set_string(ui, cb, LNV_PROP_TEXT, "typed"));
    LNV_CHECK_OK(lnv_store_get(st, "t", &v));
    LNV_CHECK(strcmp(v.u.str.ptr, "typed") == 0);

    lnv_ui_destroy(ui);
    lnv_store_destroy(st);
    lnv_context_destroy(ctx);
}

/* KI-2138 (RFC-0011 §9 Rule 2): when model->set fails (non-OOM) or notifies during set while get()
 * differs from what was written, the next update restores the model's value; if get() also fails,
 * the widget keeps its value. */
static void test_binding_model_reject_or_modify_restores_widget(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode tv, p0, p1;
    RandBindModel_ m;
    LnvBindingDesc bd = lnv_binding_desc_default();

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);

    tv.id = 0u;
    p0.id = 0u;
    p1.id = 0u;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TAB_VIEW, &tv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p0) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), tv));
    LNV_CHECK_OK(lnv_node_append(ui, tv, p0));
    LNV_CHECK_OK(lnv_node_append(ui, tv, p1));

    memset(&m, 0, sizeof(m));
    m.base.vtbl = &rb_model_vtbl_;
    m.vals[0] = 0;

    bd.model = &m.base;
    bd.path = "p0";
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(ui, tv, LNV_PROP_SELECTED_INDEX, &bd, NULL));
    p5_step(ui, 300.0f, 120.0f, 16000000LL);
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, tv, LNV_PROP_SELECTED_INDEX), 0);

    /* 1. Model set() returns LNV_ERR_UNSUPPORTED -> next update restores 0. */
    m.next_set_mode = RB_SET_REJECT_ERR;
    LNV_CHECK_OK(lnv_node_set_int(ui, tv, LNV_PROP_SELECTED_INDEX, 1));
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    p5_step(ui, 300.0f, 120.0f, 32000000LL);
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, tv, LNV_PROP_SELECTED_INDEX), 0);

    /* 2. Model set() returns LNV_OK, keeps 0, and notifies during set -> next update restores 0. */
    m.next_set_mode = RB_SET_REJECT_SILENT_NOTIFY;
    LNV_CHECK_OK(lnv_node_set_int(ui, tv, LNV_PROP_SELECTED_INDEX, 1));
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    p5_step(ui, 300.0f, 120.0f, 48000000LL);
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, tv, LNV_PROP_SELECTED_INDEX), 0);

    /* 3. Model set() returns LNV_OK, writes another value (0->1 modified to 0) and notifies -> widget gets model's value. */
    {
        LnvNode box;
        LnvWidgetClassId wid = 0u;
        LnvPropertyDesc pdesc;
        LnvWidgetClassDesc wdesc;
        LnvPropId pid = 0u;
        memset(&pdesc, 0, sizeof(pdesc));
        pdesc.name = "rejVal2138";
        pdesc.type = LNV_VALUE_INT32;
        pdesc.flags = LNV_PROP_BINDABLE;
        pdesc.default_value.type = LNV_VALUE_INT32;
        pdesc.default_value.u.i = 5;
        pdesc.min_value = -100.0f;
        pdesc.max_value = 100.0f;
        memset(&wdesc, 0, sizeof(wdesc));
        wdesc.size = (uint32_t)sizeof(wdesc);
        wdesc.name = "RejBox2138";
        wdesc.properties = &pdesc;
        wdesc.property_count = 1u;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &wdesc, &wid) == LNV_OK);
        LNV_REQUIRE(lnv_ui_find_property(ui, "rejVal2138", &pid) == LNV_OK);
        box.id = 0u;
        LNV_REQUIRE(lnv_node_create(ui, wid, &box) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), box));
        m.vals[1] = 10;
        bd.path = "p1";
        LNV_CHECK_OK(lnv_node_bind(ui, box, pid, &bd, NULL));

        m.next_set_mode = RB_SET_MODIFY_NOTIFY; /* writes 20 -> model stores 21 and notifies */
        LNV_CHECK_OK(lnv_node_set_int(ui, box, pid, 20));
        p5_step(ui, 300.0f, 120.0f, 64000000LL);
        LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, pid), 21);

        /* 4. set() fails AND get() fails -> widget keeps its current value (25). */
        m.next_set_mode = RB_SET_REJECT_ERR;
        m.fail_get = true;
        LNV_CHECK_OK(lnv_node_set_int(ui, box, pid, 25));
        p5_step(ui, 300.0f, 120.0f, 80000000LL);
        LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, pid), 25);
        m.fail_get = false;
    }

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* KI-2165 (RFC-0011 §9 Rule 3): OOM in model->set or while building the text to write (TextArea)
 * retries on subsequent update with the widget's current value, unless the model changes first. */
static void test_binding_write_back_oom_retries_on_update(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassId wid = 0u;
    LnvNode box;
    RandBindModel_ m;
    LnvPropertyDesc pdesc;
    LnvWidgetClassDesc wdesc;
    LnvPropId pid = 0u;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    memset(&pdesc, 0, sizeof(pdesc));
    pdesc.name = "oomVal2165";
    pdesc.type = LNV_VALUE_INT32;
    pdesc.flags = LNV_PROP_BINDABLE;
    pdesc.default_value.type = LNV_VALUE_INT32;
    pdesc.default_value.u.i = 1;
    pdesc.min_value = 0.0f;
    pdesc.max_value = 100.0f;
    memset(&wdesc, 0, sizeof(wdesc));
    wdesc.size = (uint32_t)sizeof(wdesc);
    wdesc.name = "OomBox2165";
    wdesc.properties = &pdesc;
    wdesc.property_count = 1u;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wdesc, &wid) == LNV_OK);
    LNV_REQUIRE(lnv_ui_find_property(ui, "oomVal2165", &pid) == LNV_OK);

    box.id = 0u;
    LNV_REQUIRE(lnv_node_create(ui, wid, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), box));
    memset(&m, 0, sizeof(m));
    m.base.vtbl = &rb_model_vtbl_;
    m.vals[0] = 5;

    bd.model = &m.base;
    bd.path = "p0";
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(ui, box, pid, &bd, NULL));
    p5_step(ui, 100.0f, 100.0f, 16000000LL);

    /* 1. set() OOMs -> widget keeps 30, model stays 5, needs_frame is true; second update still OOMs,
     * third update succeeds with current value (35). */
    m.next_set_mode = RB_SET_OOM;
    LNV_CHECK_OK(lnv_node_set_int(ui, box, pid, 30));
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, pid), 30);
    LNV_CHECK_EQ_INT(m.vals[0], 5);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));

    fi.width = 100.0f;
    fi.height = 100.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = 32000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_EQ_INT(lnv_ui_update(ui), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, pid), 30);
    LNV_CHECK_EQ_INT(m.vals[0], 5);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));

    /* Widget updates to 35 (still OOM), then memory returns -> update writes 35. */
    LNV_CHECK_OK(lnv_node_set_int(ui, box, pid, 35));
    m.next_set_mode = RB_SET_OK;
    p5_step(ui, 100.0f, 100.0f, 48000000LL);
    LNV_CHECK_EQ_INT(m.vals[0], 35);
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, pid), 35);

    /* 2. set() OOMs, then model changes externally before update -> model wins, no write-back. */
    m.next_set_mode = RB_SET_OOM;
    LNV_CHECK_OK(lnv_node_set_int(ui, box, pid, 40));
    m.next_set_mode = RB_SET_OK;
    m.set_calls[0] = 0u;
    m.vals[0] = 77;
    rb_notify_(&m, 0, "p0");
    p5_step(ui, 100.0f, 100.0f, 64000000LL);
    LNV_CHECK_EQ_U64(m.set_calls[0], 0u);
    LNV_CHECK_EQ_INT(m.vals[0], 77);
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, box, pid), 77);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);

    /* 3. TextArea snapshot OOM during typing -> next update retries and delivers full document text. */
    {
        int64_t at;
        bool saw_oom = false;
        for (at = 0; at < 30; ++at) {
            LnvContextDesc cd = lnv_context_desc_default();
            LnvTrackingAllocator tr;
            LnvAllocStats st0, st1;
            LnvStore *st = NULL;
            LnvNode ta;
            LnvEvent tev;
            LnvValue sv;
            LnvContext *tctx = NULL;
            LnvUi *tui = NULL;

            lnv_tracking_allocator_init(&tr, NULL);
            cd.allocator = &tr.iface;
            LNV_REQUIRE(lnv_context_create(&cd, &tctx) == LNV_OK);
            LNV_REQUIRE(lnv_store_create(tctx, NULL, &st) == LNV_OK);
            LNV_REQUIRE(lnv_ui_create(tctx, NULL, &tui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(tui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);

            ta.id = 0u;
            LNV_REQUIRE(lnv_node_create(tui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(tui, lnv_ui_root(tui), ta));
            sv = p5_val_str("hi");
            LNV_CHECK_OK(lnv_store_set(st, "doc", &sv));
            bd = lnv_binding_desc_default();
            bd.model = lnv_store_model(st);
            bd.path = "doc";
            bd.mode = LNV_BINDING_TWO_WAY;
            LNV_CHECK_OK(lnv_node_bind(tui, ta, LNV_PROP_TEXT, &bd, NULL));
            p5_step(tui, 200.0f, 100.0f, 16000000LL);
            LNV_CHECK_OK(lnv_node_focus(tui, ta, LNV_FOCUS_POINTER));

            memset(&tev, 0, sizeof(tev));
            tev.type = LNV_EVENT_TEXT_INPUT;
            tev.timestamp_ns = 32000000LL;
            tev.u.text.text = " there";
            LNV_CHECK_OK(lnv_ui_push_event(tui, &tev));

            fi.width = 200.0f;
            fi.height = 100.0f;
            fi.content_scale = 1.0f;
            fi.time_ns = 32000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(tui, &fi));
            lnv_tracking_allocator_stats(&tr, &st0);
            lnv_tracking_allocator_fail_after(&tr, at);
            (void)lnv_ui_update(tui);
            lnv_tracking_allocator_fail_after(&tr, -1);
            lnv_tracking_allocator_stats(&tr, &st1);

            /* Next update with memory available must reconcile store with TextArea's live text! */
            p5_step(tui, 200.0f, 100.0f, 48000000LL);
            {
                const char *ta_txt = lnv_node_get_string(tui, ta, LNV_PROP_TEXT, NULL);
                LNV_CHECK_OK(lnv_store_get(st, "doc", &sv));
                if (strcmp(ta_txt, sv.u.str.ptr) != 0) {
                    lnv_test_failf(__FILE__, __LINE__, "TextArea OOM at=%d: widget=\"%s\" store=\"%s\"",
                                   (int)at, ta_txt, sv.u.str.ptr);
                }
            }
            if (st1.failed_count > st0.failed_count) saw_oom = true;

            lnv_ui_destroy(tui);
            lnv_store_destroy(st);
            lnv_context_destroy(tctx);
            lnv_tracking_allocator_destroy(&tr);
            if (st1.failed_count == st0.failed_count) break;
        }
        LNV_CHECK(saw_oom);
    }
}

typedef struct RbOracleSlot_ {
    int32_t val;
    bool bound;
    int path;
    LnvBindingMode mode;
    bool dirty;
    bool retry_write;
} RbOracleSlot_;

typedef struct RbOracle_ {
    int32_t mval[4];
    uint32_t set_calls[4];
    uint32_t notify_calls[4];
    RbOracleSlot_ slots[6];
    int dirty_q[512];
    int dirty_head;
    int dirty_tail;
} RbOracle_;

static void rb_oracle_mark_dirty_(RbOracle_ *o, int si)
{
    if (!o->slots[si].dirty) {
        o->slots[si].dirty = true;
        o->dirty_q[o->dirty_tail++] = si;
    }
}

static void rb_oracle_model_ext_(RbOracle_ *o, int pi, int32_t v)
{
    int i;
    o->mval[pi] = v;
    o->notify_calls[pi]++;
    for (i = 0; i < 6; ++i) {
        if (o->slots[i].bound && o->slots[i].path == pi) {
            o->slots[i].retry_write = false;
            rb_oracle_mark_dirty_(o, i);
        }
    }
}

static void rb_oracle_write_back_(RbOracle_ *o, int si, int set_mode, bool in_update)
{
    RbOracleSlot_ *s = &o->slots[si];
    int pi, j;
    int32_t wv;
    if (!s->bound || s->mode != LNV_BINDING_TWO_WAY) return;
    if (in_update && s->dirty) return;
    pi = s->path;
    wv = s->val;
    o->set_calls[pi]++;
    s->dirty = false;
    if (set_mode == RB_SET_OOM) {
        s->retry_write = true;
        return;
    }
    s->retry_write = false;
    if (set_mode == RB_SET_REJECT_ERR) {
        rb_oracle_mark_dirty_(o, si);
        return;
    }
    if (set_mode == RB_SET_REJECT_SILENT_NOTIFY) {
        o->notify_calls[pi]++;
        for (j = 0; j < 6; ++j) {
            if (o->slots[j].bound && o->slots[j].path == pi && j != si) {
                o->slots[j].retry_write = false;
                rb_oracle_mark_dirty_(o, j);
            }
        }
        if (o->mval[pi] != wv) rb_oracle_mark_dirty_(o, si);
        return;
    }
    if (set_mode == RB_SET_MODIFY_NOTIFY) {
        o->mval[pi] = (wv < 50) ? (wv + 1) : (wv - 1);
        o->notify_calls[pi]++;
        for (j = 0; j < 6; ++j) {
            if (o->slots[j].bound && o->slots[j].path == pi && j != si) {
                o->slots[j].retry_write = false;
                rb_oracle_mark_dirty_(o, j);
            }
        }
        rb_oracle_mark_dirty_(o, si);
        return;
    }
    o->mval[pi] = wv;
    o->notify_calls[pi]++;
    for (j = 0; j < 6; ++j) {
        if (o->slots[j].bound && o->slots[j].path == pi && j != si) {
            o->slots[j].retry_write = false;
            rb_oracle_mark_dirty_(o, j);
        }
    }
}

static void rb_oracle_set_prop_(RbOracle_ *o, int si, int32_t v, bool from_binding, int set_mode, bool in_update)
{
    RbOracleSlot_ *s = &o->slots[si];
    bool is_a = (si % 2) == 0;
    int32_t eff = is_a ? (v < 0 ? 0 : (v > 50 ? 50 : v)) : v;
    if (s->val == eff && (!is_a || s->val == v)) return;
    s->val = eff;
    if (is_a && eff == 0 && o->slots[si + 1].val != 0) {
        o->slots[si + 1].val = 0;
        rb_oracle_write_back_(o, si + 1, set_mode, in_update);
    }
    if (!from_binding) {
        rb_oracle_write_back_(o, si, set_mode, in_update);
    }
}

static void rb_oracle_flush_dirty_(RbOracle_ *o, int set_mode)
{
    int round;
    for (round = 0; round < 8 && o->dirty_head < o->dirty_tail; ++round) {
        int end = o->dirty_tail;
        while (o->dirty_head < end) {
            int si = o->dirty_q[o->dirty_head++];
            if (o->slots[si].bound && o->slots[si].dirty) {
                int32_t mv = o->mval[o->slots[si].path];
                o->slots[si].dirty = false;
                rb_oracle_set_prop_(o, si, mv, true, set_mode, true);
            }
        }
    }
    if (o->dirty_head >= o->dirty_tail) {
        o->dirty_head = 0;
        o->dirty_tail = 0;
    }
}

static void rb_oracle_update_(RbOracle_ *o, int set_mode)
{
    int i;
    bool retry_tried[6] = {false, false, false, false, false, false};
    rb_oracle_flush_dirty_(o, set_mode);
    for (i = 0; i < 6; ++i) {
        if (o->slots[i].bound && o->slots[i].retry_write && !o->slots[i].dirty && !retry_tried[i]) {
            retry_tried[i] = true;
            rb_oracle_write_back_(o, i, set_mode, true);
        }
    }
    rb_oracle_flush_dirty_(o, set_mode);
}

static uint32_t rb_rng_(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

/* What a converter makes for the model is not for a property: it can be a string that the UI could not keep. */
typedef struct RawStrModel_ {
    LnvModel base;
    char text[8];
    size_t len;
    uint32_t sets;
} RawStrModel_;

static LnvResult rs_get_(LnvModel *model, const char *path, LnvValue *out_value)
{
    (void)model;
    (void)path;
    *out_value = lnv_value_string("a", 1u);
    return LNV_OK;
}

static LnvResult rs_set_(LnvModel *model, const char *path, const LnvValue *value)
{
    RawStrModel_ *m = (RawStrModel_ *)model;
    (void)path;
    if (value->type != LNV_VALUE_STRING || value->u.str.len > sizeof(m->text)) return LNV_ERR_INVALID_ARGUMENT;
    memcpy(m->text, value->u.str.ptr, value->u.str.len);
    m->len = value->u.str.len;
    m->sets++;
    return LNV_OK;
}

static LnvResult rs_sub_(LnvModel *model, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token)
{
    (void)model;
    (void)path;
    (void)fn;
    (void)user;
    *out_token = 1u;
    return LNV_OK;
}

static void rs_unsub_(LnvModel *model, uint64_t token)
{
    (void)model;
    (void)token;
}

static const LnvModelVtbl rs_vtbl_ = {(uint32_t)sizeof(LnvModelVtbl), rs_get_, rs_set_, rs_sub_, rs_unsub_};

static LnvResult rs_convert_(void *user, const LnvValue *in, LnvValue *out, bool to_model)
{
    static const unsigned char latin1[3] = {0x63u, 0x61u, 0xE9u};
    (void)user;
    *out = *in;
    if (to_model) {
        out->u.str.ptr = (const char *)latin1;
        out->u.str.len = sizeof(latin1);
    }
    return LNV_OK;
}

static void test_binding_write_back_of_what_no_property_holds(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode box = {0u};
    RawStrModel_ m;
    LnvBindingDesc bd = lnv_binding_desc_default();

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), box));
    memset(&m, 0, sizeof(m));
    m.base.vtbl = &rs_vtbl_;
    bd.model = &m.base;
    bd.path = "p";
    bd.mode = LNV_BINDING_TWO_WAY;
    bd.convert = rs_convert_;
    LNV_CHECK_OK(lnv_node_bind(ui, box, LNV_PROP_TEXT, &bd, NULL));
    p5_step(ui, 100.0f, 100.0f, 16000000LL);
    LNV_CHECK_OK(lnv_node_set_string(ui, box, LNV_PROP_TEXT, "b"));
    LNV_CHECK_EQ_U64(m.sets, 1u);
    LNV_CHECK(m.len == 3u && (unsigned char)m.text[2] == 0xE9u);
    p5_step(ui, 100.0f, 100.0f, 32000000LL);
    LNV_CHECK_EQ_U64(m.sets, 1u);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static uint32_t rg_left_ = 0u; /* the allocation that fails; 0: none */

static void *rg_alloc_(void *user, size_t size, size_t align)
{
    const LnvAllocator *d = (const LnvAllocator *)user;
    return rg_left_ != 0u && --rg_left_ == 0u ? NULL : d->alloc(d->user, size, align);
}

static void *rg_realloc_(void *user, void *p, size_t o, size_t n, size_t align)
{
    const LnvAllocator *d = (const LnvAllocator *)user;
    return n > o && rg_left_ != 0u && --rg_left_ == 0u ? NULL : d->realloc(d->user, p, o, n, align);
}

/* Whichever allocation fails while a binding is replaced: the one from before goes on, and nothing has changed. */
static LnvResult rg_get_(LnvModel *model, const char *path, LnvValue *out_value)
{
    static const LnvGradientStop two[2] = {{0.0f, {255u, 0u, 0u, 255u}}, {1.0f, {0u, 0u, 255u, 255u}}};
    RandBindModel_ *m = (RandBindModel_ *)model;
    (void)path;
    *out_value = lnv_value_brush(lnv_paint_solid(lnv_color8((uint8_t)m->vals[0], 0u, 0u, 255u)));
    if (m->vals[1] != 0) {
        out_value->u.brush.kind = LNV_PAINT_LINEAR_GRADIENT;
        out_value->u.brush.p1 = lnv_vec2(1.0f, 0.0f);
        out_value->u.brush.stops = two;
        out_value->u.brush.stop_count = 2u;
    }
    return LNV_OK;
}

static LnvResult rg_set_(LnvModel *model, const char *path, const LnvValue *value)
{
    (void)path;
    (void)value;
    ((RandBindModel_ *)model)->set_calls[0]++;
    return LNV_OK;
}

static const LnvModelVtbl rg_vtbl_ = {(uint32_t)sizeof(LnvModelVtbl), rg_get_, rg_set_, rb_sub_, rb_unsub_};

static void test_binding_rebind_out_of_memory(void)
{
    uint32_t mode, at;
    for (mode = 0u; mode < 2u; ++mode) {
        bool done = false;
        for (at = 1u; at < 60u && !done; ++at) {
            LnvAllocator a;
            LnvContextDesc cd = lnv_context_desc_default();
            LnvContext *ctx = NULL;
            LnvUi *ui = NULL;
            LnvNode box = {0u};
            RandBindModel_ was, now;
            LnvBindingDesc bd = lnv_binding_desc_default();
            LnvValue v;
            LnvResult r;

            memset(&a, 0, sizeof(a));
            a.size = (uint32_t)sizeof(a);
            a.alloc = rg_alloc_;
            a.realloc = rg_realloc_;
            a.free = dz_oom_free_;
            a.user = (void *)(uintptr_t)lnv_default_allocator();
            cd.allocator = &a;
            LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
            LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &box) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), box));
            memset(&was, 0, sizeof(was));
            memset(&now, 0, sizeof(now));
            was.base.vtbl = now.base.vtbl = &rg_vtbl_;
            was.vals[0] = 10;
            now.vals[1] = 1;
            bd.model = &was.base;
            bd.path = "p0";
            bd.mode = LNV_BINDING_TWO_WAY;
            LNV_CHECK_OK(lnv_node_bind(ui, box, LNV_PROP_BACKGROUND, &bd, NULL));
            p5_step(ui, 100.0f, 100.0f, 16000000LL);
            bd.model = &now.base;
            bd.mode = mode == 0u ? LNV_BINDING_TWO_WAY : LNV_BINDING_ONE_TIME;
            rg_left_ = at;
            r = lnv_node_bind(ui, box, LNV_PROP_BACKGROUND, &bd, NULL);
            rg_left_ = 0u;
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK_OK(lnv_node_get(ui, box, LNV_PROP_BACKGROUND, &v));
            if (r == LNV_OK) {
                done = true;
                LNV_CHECK_EQ_U64(v.u.brush.stop_count, 2u);
            } else {
                LNV_CHECK(v.u.brush.kind == LNV_PAINT_SOLID && v.u.brush.color.r == 10u);
                was.vals[0] = 20;
                rb_notify_(&was, 0, "p0");
                p5_step(ui, 100.0f, 100.0f, 32000000LL);
                LNV_CHECK_OK(lnv_node_get(ui, box, LNV_PROP_BACKGROUND, &v));
                LNV_CHECK(v.u.brush.kind == LNV_PAINT_SOLID && v.u.brush.color.r == 20u);
            }
            LNV_CHECK_EQ_U64(was.set_calls[0], 0u);
            lnv_ui_destroy(ui);
            lnv_context_destroy(ctx);
        }
        LNV_CHECK(done && at > 3u);
    }
}

/* What a binding calls is code of the application, and that can do anything to the binding: cancel it, make another one, set the property. */
typedef struct BusyModel_ {
    LnvModel base;
    char text[24];
    char path[24]; /* the path that `get` was given, looked at once more after `in_get` */
    LnvModelChangedFn fn;
    void *fn_user;
    uint32_t subs;
    LnvResult set_r;
    bool other_type; /* `get` gives a number */
    void (*in_get)(void);   /* each is called once */
    void (*in_unsub)(void);
} BusyModel_;

static struct {
    LnvUi *ui;
    LnvNode node;
    LnvPropId prop;
    LnvSubscription sub;
    BusyModel_ m[3];
    void (*in_changed)(void);
    void (*in_convert)(void);
    char converted[24]; /* the value that the converter was given, looked at after `in_convert` */
} g_busy_;

static void busy_run_(void (**what)(void))
{
    void (*fn)(void) = *what;
    *what = NULL;
    if (fn != NULL) fn();
}

static void busy_copy_(char dst[24], const char *src, size_t len)
{
    if (len > 23u) len = 23u;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static LnvResult busy_get_(LnvModel *model, const char *path, LnvValue *out_value)
{
    BusyModel_ *m = (BusyModel_ *)model;
    busy_run_(&m->in_get);
    busy_copy_(m->path, path, 5u); /* all of them are that long */
    *out_value = m->other_type ? lnv_value_int(3) : lnv_value_string(m->text, strlen(m->text));
    return LNV_OK;
}

static LnvResult busy_set_(LnvModel *model, const char *path, const LnvValue *value)
{
    BusyModel_ *m = (BusyModel_ *)model;
    const LnvResult r = m->set_r;
    LNV_UNUSED(path);
    m->set_r = LNV_OK;
    if (r == LNV_OK) busy_copy_(m->text, value->u.str.ptr, value->u.str.len);
    return r;
}

static LnvResult busy_sub_(LnvModel *model, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token)
{
    BusyModel_ *m = (BusyModel_ *)model;
    LNV_UNUSED(path);
    m->fn = fn;
    m->fn_user = user;
    m->subs++;
    *out_token = 1u;
    return LNV_OK;
}

static void busy_unsub_(LnvModel *model, uint64_t token)
{
    BusyModel_ *m = (BusyModel_ *)model;
    LNV_UNUSED(token);
    m->subs--;
    busy_run_(&m->in_unsub);
}

static const LnvModelVtbl busy_vtbl_ = {(uint32_t)sizeof(LnvModelVtbl), busy_get_, busy_set_, busy_sub_, busy_unsub_};

static LnvResult busy_convert_(void *user, const LnvValue *in, LnvValue *out, bool to_model)
{
    LNV_UNUSED(user);
    *out = *in;
    if (to_model) {
        busy_run_(&g_busy_.in_convert);
        busy_copy_(g_busy_.converted, in->u.str.ptr, in->u.str.len);
    }
    return LNV_OK;
}

static void busy_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LNV_UNUSED(self);
    if (prop == g_busy_.prop) busy_run_(&g_busy_.in_changed);
}

static void busy_free_(void *user, void *p, size_t size, size_t align)
{
    const LnvAllocator *d = (const LnvAllocator *)user;
    if (p != NULL) memset(p, 0xDD, size); /* whoever still looks at it sees that */
    d->free(d->user, p, size, align);
}

static LnvContext *busy_open_(void)
{
    static LnvAllocator a; /* the context keeps it */
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPropertyDesc pdesc;
    LnvWidgetClassDesc wdesc;
    LnvWidgetCallbacks cb;
    LnvWidgetClassId wid = 0u;
    uint32_t i;
    memset(&g_busy_, 0, sizeof(g_busy_));
    memset(&a, 0, sizeof(a));
    a.size = (uint32_t)sizeof(a);
    a.alloc = rg_alloc_;
    a.realloc = rg_realloc_;
    a.free = busy_free_;
    a.user = (void *)(uintptr_t)lnv_default_allocator();
    cd.allocator = &a;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return NULL;
    if (lnv_ui_create(ctx, NULL, &g_busy_.ui) != LNV_OK) {
        lnv_context_destroy(ctx);
        return NULL;
    }
    memset(&pdesc, 0, sizeof(pdesc));
    pdesc.name = "busyText";
    pdesc.type = LNV_VALUE_STRING;
    pdesc.flags = LNV_PROP_BINDABLE;
    pdesc.default_value = lnv_value_string("", 0u);
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.property_changed = busy_changed_;
    memset(&wdesc, 0, sizeof(wdesc));
    wdesc.size = (uint32_t)sizeof(wdesc);
    wdesc.name = "Busy";
    wdesc.callbacks = &cb;
    wdesc.properties = &pdesc;
    wdesc.property_count = 1u;
    LNV_CHECK_OK(lnv_ui_register_widget(g_busy_.ui, &wdesc, &wid));
    LNV_CHECK_OK(lnv_ui_find_property(g_busy_.ui, "busyText", &g_busy_.prop));
    LNV_CHECK_OK(lnv_node_create(g_busy_.ui, wid, &g_busy_.node));
    LNV_CHECK_OK(lnv_node_append(g_busy_.ui, lnv_ui_root(g_busy_.ui), g_busy_.node));
    for (i = 0u; i < 3u; ++i) {
        g_busy_.m[i].base.vtbl = &busy_vtbl_;
        (void)snprintf(g_busy_.m[i].text, sizeof(g_busy_.m[i].text), "value %u", (unsigned)i);
    }
    return ctx;
}

static void busy_close_(LnvContext *ctx)
{
    lnv_ui_destroy(g_busy_.ui);
    LNV_CHECK_EQ_U64(g_busy_.m[0].subs + g_busy_.m[1].subs + g_busy_.m[2].subs, 0u);
    lnv_context_destroy(ctx);
}

static LnvResult busy_bind_(uint32_t i, LnvBindingMode mode)
{
    LnvBindingDesc bd = lnv_binding_desc_default();
    bd.model = &g_busy_.m[i].base;
    bd.path = "a.b.c";
    bd.mode = mode;
    bd.convert = busy_convert_;
    return lnv_node_bind(g_busy_.ui, g_busy_.node, g_busy_.prop, &bd, &g_busy_.sub);
}

static const char *busy_text_(void)
{
    size_t len = 0u;
    return lnv_node_get_string(g_busy_.ui, g_busy_.node, g_busy_.prop, &len);
}

static void busy_cancel_(void) { lnv_ui_unsubscribe(g_busy_.ui, g_busy_.sub); }
static void busy_clear_(void) { LNV_CHECK_OK(lnv_node_clear(g_busy_.ui, g_busy_.node, g_busy_.prop)); }
static void busy_type_(void) { LNV_CHECK_OK(lnv_node_set_string(g_busy_.ui, g_busy_.node, g_busy_.prop, "typed")); }
static void busy_bind_third_(void) { LNV_CHECK_OK(busy_bind_(2u, LNV_BINDING_TWO_WAY)); }

static void test_binding_cancelled_by_what_it_calls(void)
{
    LnvContext *ctx = busy_open_();
    LNV_REQUIRE(ctx != NULL);
    /* In `get`: the path that it has been given is still there. */
    LNV_CHECK_OK(busy_bind_(0u, LNV_BINDING_ONE_WAY));
    p5_step(g_busy_.ui, 100.0f, 100.0f, 16000000LL);
    g_busy_.m[0].in_get = busy_cancel_;
    g_busy_.m[0].fn(g_busy_.m[0].fn_user, "a.b.c");
    p5_step(g_busy_.ui, 100.0f, 100.0f, 32000000LL);
    LNV_CHECK_EQ_U64(g_busy_.m[0].subs, 0u);
    LNV_CHECK(strcmp(g_busy_.m[0].path, "a.b.c") == 0);

    /* In the converter, when a value that the model had no memory for is written once more: so is the value. */
    LNV_CHECK_OK(busy_bind_(1u, LNV_BINDING_TWO_WAY));
    g_busy_.m[1].set_r = LNV_ERR_OUT_OF_MEMORY;
    LNV_CHECK_OK(lnv_node_set_string(g_busy_.ui, g_busy_.node, g_busy_.prop, "written twice"));
    LNV_CHECK(strcmp(g_busy_.m[1].text, "value 1") == 0);
    g_busy_.in_convert = busy_clear_;
    g_busy_.converted[0] = '\0';
    p5_step(g_busy_.ui, 100.0f, 100.0f, 48000000LL);
    LNV_CHECK(g_busy_.in_convert == NULL);
    LNV_CHECK(strcmp(g_busy_.converted, "written twice") == 0);
    LNV_CHECK_EQ_U64(g_busy_.m[1].subs, 0u);
    busy_close_(ctx);
}

static void test_binding_of_other_types_and_of_a_node_that_leaves(void)
{
    const LnvValue fade = lnv_value_flags(1u);
    LnvContext *ctx = busy_open_();
    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK_OK(busy_bind_(0u, LNV_BINDING_ONE_WAY));
    p5_step(g_busy_.ui, 100.0f, 100.0f, 16000000LL);
    /* A value that is no text: the text stays, and so does the binding. */
    g_busy_.m[0].other_type = true;
    g_busy_.m[0].fn(g_busy_.m[0].fn_user, "a.b.c");
    p5_step(g_busy_.ui, 100.0f, 100.0f, 32000000LL);
    LNV_CHECK(strcmp(busy_text_(), "value 0") == 0);
    g_busy_.m[0].other_type = false;
    busy_copy_(g_busy_.m[0].text, "another", 7u);
    g_busy_.m[0].fn(g_busy_.m[0].fn_user, "a.b.c");
    p5_step(g_busy_.ui, 100.0f, 100.0f, 48000000LL);
    LNV_CHECK(strcmp(busy_text_(), "another") == 0);

    /* The picture of the node fades, but the model has nothing to do with it any more. */
    LNV_CHECK_OK(lnv_ui_enable_motion(g_busy_.ui));
    LNV_CHECK_OK(lnv_node_set_length(g_busy_.ui, g_busy_.node, LNV_PROP_WIDTH, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set_length(g_busy_.ui, g_busy_.node, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set(g_busy_.ui, g_busy_.node, LNV_PROP_EXIT_MOTION, &fade));
    p5_step(g_busy_.ui, 100.0f, 100.0f, 64000000LL);
    p5_step(g_busy_.ui, 100.0f, 100.0f, 80000000LL);
    LNV_CHECK(!lnv_ui_needs_frame(g_busy_.ui, NULL));
    lnv_node_destroy(g_busy_.ui, g_busy_.node);
    LNV_CHECK(lnv_ui_needs_frame(g_busy_.ui, NULL));
    LNV_CHECK_EQ_U64(g_busy_.m[0].subs, 0u);
    busy_close_(ctx);
}

static void test_binding_replaced_by_what_replacing_calls(void)
{
    static void (*const what[4])(void) = {busy_bind_third_, busy_type_, busy_clear_, busy_cancel_};
    uint32_t mode, where, i, k;
    for (where = 0u; where < 3u; ++where) {
        for (i = 0u; i < 4u; ++i) {
            for (mode = 0u; mode < 3u; ++mode) {
                static const LnvBindingMode modes[3] = {LNV_BINDING_TWO_WAY, LNV_BINDING_ONE_WAY, LNV_BINDING_ONE_TIME};
                LnvContext *ctx = busy_open_();
                uint32_t subs = 0u;
                LNV_REQUIRE(ctx != NULL);
                if (where == 1u && i == 1u) { /* a value set by the one that hears of it: as without bindings */
                    busy_close_(ctx);
                    continue;
                }
                LNV_CHECK_OK(busy_bind_(0u, LNV_BINDING_TWO_WAY));
                p5_step(g_busy_.ui, 100.0f, 100.0f, 16000000LL);
                if (where == 0u) g_busy_.m[0].in_unsub = what[i];
                else if (where == 1u) g_busy_.in_changed = what[i];
                else g_busy_.m[1].in_get = what[i];
                LNV_CHECK_OK(busy_bind_(1u, modes[mode]));
                p5_step(g_busy_.ui, 100.0f, 100.0f, 32000000LL);
                for (k = 0u; k < 3u; ++k) subs += g_busy_.m[k].subs;
                LNV_CHECK(subs <= 1u); /* a property has one binding */
                LNV_CHECK_EQ_U64(g_busy_.m[0].subs, 0u);
                if (i == 0u) LNV_CHECK_EQ_U64(g_busy_.m[2].subs, 1u); /* the last one */
                for (k = 0u; k < 3u; ++k) {
                    if (g_busy_.m[k].subs != 0u && (k == 2u || mode == 0u || i != 1u)) LNV_CHECK(strcmp(busy_text_(), g_busy_.m[k].text) == 0);
                }
                busy_close_(ctx);
            }
        }
    }
}

static void test_binding_random_diff_two_way_rules(void)
{
    static const char *const k_paths[4] = {"p0", "p1", "p2", "p3"};
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvWidgetClassId wid = 0u;
    LnvNode nodes[3];
    LnvSubscription subs[6];
    RandBindModel_ model;
    RbOracle_ oracle;
    LnvPropertyDesc pdescs[2];
    LnvWidgetClassDesc wdesc;
    uint32_t rng = 0xB1D51701u;
    int step, i;
    int64_t ts = 1000000LL;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    memset(pdescs, 0, sizeof(pdescs));
    pdescs[0].name = "rbValA";
    pdescs[0].type = LNV_VALUE_INT32;
    pdescs[0].flags = LNV_PROP_BINDABLE;
    pdescs[0].default_value.type = LNV_VALUE_INT32;
    pdescs[0].default_value.u.i = 10;
    pdescs[0].min_value = -100.0f;
    pdescs[0].max_value = 200.0f;
    pdescs[1].name = "rbValB";
    pdescs[1].type = LNV_VALUE_INT32;
    pdescs[1].flags = LNV_PROP_BINDABLE;
    pdescs[1].default_value.type = LNV_VALUE_INT32;
    pdescs[1].default_value.u.i = 10;
    pdescs[1].min_value = -100.0f;
    pdescs[1].max_value = 200.0f;

    memset(&wdesc, 0, sizeof(wdesc));
    wdesc.size = (uint32_t)sizeof(wdesc);
    wdesc.name = "RandBindBox";
    wdesc.properties = pdescs;
    wdesc.property_count = 2u;
    wdesc.callbacks = rb_widget_cbs_();
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wdesc, &wid) == LNV_OK);
    LNV_REQUIRE(lnv_ui_find_property(ui, "rbValA", &rb_prop_a_) == LNV_OK);
    LNV_REQUIRE(lnv_ui_find_property(ui, "rbValB", &rb_prop_b_) == LNV_OK);

    memset(&model, 0, sizeof(model));
    model.base.vtbl = &rb_model_vtbl_;
    model.ui = ui;
    memset(&oracle, 0, sizeof(oracle));
    for (i = 0; i < 4; ++i) {
        model.vals[i] = 10 + i * 5;
        oracle.mval[i] = model.vals[i];
    }
    for (i = 0; i < 3; ++i) {
        nodes[i].id = 0u;
        LNV_REQUIRE(lnv_node_create(ui, wid, &nodes[i]) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), nodes[i]));
        oracle.slots[i * 2].val = 10;
        oracle.slots[i * 2 + 1].val = 10;
    }
    for (i = 0; i < 6; ++i) subs[i].id = 0u;

    for (i = 0; i < 6; ++i) {
        LnvBindingDesc bd = lnv_binding_desc_default();
        int pi = i % 4;
        bd.model = &model.base;
        bd.path = k_paths[pi];
        bd.mode = LNV_BINDING_TWO_WAY;
        LNV_CHECK_OK(lnv_node_bind(ui, nodes[i / 2], (i % 2 == 0) ? rb_prop_a_ : rb_prop_b_, &bd, &subs[i]));
        oracle.slots[i].bound = true;
        oracle.slots[i].path = pi;
        oracle.slots[i].mode = LNV_BINDING_TWO_WAY;
        oracle.slots[i].val = oracle.mval[pi];
    }
    p5_step(ui, 200.0f, 200.0f, ts);

    for (step = 0; step < 400; ++step) {
        uint32_t op = rb_rng_(&rng) % 100u;
        if (op < 25u) {
            int pi = (int)(rb_rng_(&rng) % 4u);
            int32_t nv = (rb_rng_(&rng) % 5u == 0u) ? 0 : (int32_t)(1u + (rb_rng_(&rng) % 50u));
            model.vals[pi] = nv;
            rb_notify_(&model, pi, k_paths[pi]);
            rb_oracle_model_ext_(&oracle, pi, nv);
        } else if (op < 55u) {
            int si = (int)(rb_rng_(&rng) % 6u);
            LnvPropId pid = (si % 2 == 0) ? rb_prop_a_ : rb_prop_b_;
            int32_t nv = (rb_rng_(&rng) % 4u == 0u) ? (55 + (int32_t)(rb_rng_(&rng) % 20u))
                                                     : (int32_t)(rb_rng_(&rng) % 51u);
            int sm = (int)(rb_rng_(&rng) % 5u);
            if (nv != oracle.slots[si].val) {
                model.next_set_mode = sm;
                LNV_CHECK_OK(lnv_node_set_int(ui, nodes[si / 2], pid, nv));
                rb_oracle_set_prop_(&oracle, si, nv, false, sm, false);
                model.next_set_mode = RB_SET_OK;
            }
        } else if (op < 70u) {
            int si = (int)(rb_rng_(&rng) % 6u);
            LnvPropId pid = (si % 2 == 0) ? rb_prop_a_ : rb_prop_b_;
            LnvBindingDesc bd = lnv_binding_desc_default();
            uint32_t kind = rb_rng_(&rng) % 4u;
            bd.model = &model.base;
            if (kind == 0u || kind == 1u) {
                LnvResult r;
                bd.path = (kind == 0u) ? "bad_err" : "bad_type";
                bd.mode = (rb_rng_(&rng) & 1u) ? LNV_BINDING_TWO_WAY : LNV_BINDING_ONE_TIME;
                r = lnv_node_bind(ui, nodes[si / 2], pid, &bd, NULL);
                LNV_CHECK(r != LNV_OK);
            } else {
                int pi = (int)(rb_rng_(&rng) % 4u);
                LnvSubscription nsub;
                nsub.id = 0u;
                bd.path = k_paths[pi];
                bd.mode = (kind == 2u) ? LNV_BINDING_TWO_WAY : LNV_BINDING_ONE_WAY;
                model.next_set_mode = RB_SET_OK;
                LNV_CHECK_OK(lnv_node_bind(ui, nodes[si / 2], pid, &bd, &nsub));
                subs[si] = nsub;
                oracle.slots[si].bound = true;
                oracle.slots[si].path = pi;
                oracle.slots[si].mode = bd.mode;
                oracle.slots[si].dirty = false;
                oracle.slots[si].retry_write = false;
                rb_oracle_set_prop_(&oracle, si, oracle.mval[pi], true, RB_SET_OK, false);
            }
        } else if (op < 78u) {
            int si = (int)(rb_rng_(&rng) % 6u);
            if (oracle.slots[si].bound) {
                lnv_ui_unsubscribe(ui, subs[si]);
                subs[si].id = 0u;
                oracle.slots[si].bound = false;
                oracle.slots[si].dirty = false;
                oracle.slots[si].retry_write = false;
            }
        } else {
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            LnvResult ur;
            int sm = (rb_rng_(&rng) % 5u == 0u) ? RB_SET_OOM : RB_SET_OK;
            model.next_set_mode = sm;
            ts += 16000000LL;
            fi.width = 200.0f;
            fi.height = 200.0f;
            fi.content_scale = 1.0f;
            fi.time_ns = ts;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            ur = lnv_ui_update(ui);
            LNV_CHECK(ur == LNV_OK || (sm == RB_SET_OOM && ur == LNV_ERR_OUT_OF_MEMORY));
            rb_oracle_update_(&oracle, sm);
            model.next_set_mode = RB_SET_OK;

            for (i = 0; i < 6; ++i) {
                int32_t got = lnv_node_get_int(ui, nodes[i / 2], (i % 2 == 0) ? rb_prop_a_ : rb_prop_b_);
                if (got != oracle.slots[i].val) {
                    lnv_test_failf(__FILE__, __LINE__,
                                   "step %d slot %d (node %d prop %c): got=%d expected=%d (bound=%d path=%d)",
                                   step, i, i / 2, (i % 2 == 0) ? 'A' : 'B', got, oracle.slots[i].val,
                                   (int)oracle.slots[i].bound, oracle.slots[i].path);
                    goto done;
                }
            }
            for (i = 0; i < 4; ++i) {
                if (model.vals[i] != oracle.mval[i] || model.set_calls[i] != oracle.set_calls[i] ||
                    model.notify_calls[i] != oracle.notify_calls[i]) {
                    lnv_test_failf(__FILE__, __LINE__,
                                   "step %d path p%d: model=(val=%d set=%u ntf=%u) oracle=(val=%d set=%u ntf=%u)",
                                   step, i, model.vals[i], model.set_calls[i], model.notify_calls[i],
                                   oracle.mval[i], oracle.set_calls[i], oracle.notify_calls[i]);
                    goto done;
                }
            }
        }
    }

done:
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* KI-2144: Mutually anchored popups (A anchored inside B, B anchored inside A; also 3-cycle)
 * must not cause an infinite style-recompute loop. */
static void ki2144_log_cb_(void *user, const LnvLogRecord *record)
{
    uint32_t *unsettled = (uint32_t *)user;
    if (record != NULL && record->message != NULL &&
        strstr(record->message, "styles have not settled") != NULL) {
        (*unsettled)++;
    }
}

static void test_popup_mutually_anchored_popups_settle(void)
{
    int cycle_len;
    for (cycle_len = 2; cycle_len <= 3; ++cycle_len) {
        LnvContext *ctx = NULL;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvLogSink sink;
        LnvUi *ui = NULL;
        LnvNode p = {0u}, pop_a = {0u}, in_a = {0u}, pop_b = {0u}, in_b = {0u}, pop_c = {0u};
        LnvPopupDesc pd;
        LnvUiFrameInfo fi;
        LnvValue v;
        uint32_t unsettled = 0u;
        int i;

        memset(&sink, 0, sizeof(sink));
        sink.size = (uint32_t)sizeof(sink);
        sink.write = ki2144_log_cb_;
        sink.user = &unsettled;
        sink.min_level = LNV_LOG_WARN;
        cd.log = &sink;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_float(ui, lnv_ui_root(ui), LNV_PROP_FONT_SIZE, 18.0f));

        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &p));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), p));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &pop_a));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &in_a));
        LNV_CHECK_OK(lnv_node_append(ui, pop_a, in_a));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &pop_b));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &in_b));
        LNV_CHECK_OK(lnv_node_append(ui, pop_b, in_b));

        pd = lnv_popup_desc_default();
        pd.content = pop_a;
        pd.anchor = p;
        pd.flags = LNV_POPUP_NO_FOCUS;
        LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));

        pd.content = pop_b;
        pd.anchor = in_a;
        LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));

        if (cycle_len == 3) {
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &pop_c));
            pd.content = pop_c;
            pd.anchor = in_b;
            LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
            LNV_CHECK_OK(lnv_node_append(ui, pop_c, p));
        } else {
            LNV_CHECK_OK(lnv_node_append(ui, pop_b, p));
        }

        for (i = 0; i < 20; ++i) {
            memset(&fi, 0, sizeof(fi));
            fi.size = (uint32_t)sizeof(fi);
            fi.width = 400.0f;
            fi.height = 300.0f;
            fi.content_scale = 1.0f;
            fi.time_ns = (int64_t)(i + 1) * 16 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            if (!lnv_ui_needs_frame(ui, NULL)) break;
        }
        LNV_CHECK(i < 20);
        LNV_CHECK_EQ_U64(unsettled, 0u);
        memset(&v, 0, sizeof(v));
        LNV_CHECK_OK(lnv_node_get(ui, pop_a, LNV_PROP_FONT_SIZE, &v));
        LNV_CHECK_NEAR(v.u.f, 18.0f, 0.01f);

        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

typedef struct Ki398AllocState_ {
    const LnvAllocator *base;
    int64_t fail_after; /* < 0: disabled; 0: fail this and all subsequent allocs; > 0: countdown */
    uint64_t hits;
} Ki398AllocState_;

static void *ki398_alloc_(void *user, size_t size, size_t align)
{
    Ki398AllocState_ *s = (Ki398AllocState_ *)user;
    if (s->fail_after >= 0) {
        if (s->fail_after == 0) {
            s->hits++;
            return NULL;
        }
        s->fail_after--;
    }
    return s->base->alloc(NULL, size, align);
}

static void *ki398_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    Ki398AllocState_ *s = (Ki398AllocState_ *)user;
    if (new_size > old_size && s->fail_after >= 0) {
        if (s->fail_after == 0) {
            s->hits++;
            return NULL;
        }
        s->fail_after--;
    }
    return s->base->realloc(NULL, ptr, old_size, new_size, align);
}

static void ki398_free_(void *user, void *ptr, size_t size, size_t align)
{
    Ki398AllocState_ *s = (Ki398AllocState_ *)user;
    s->base->free(NULL, ptr, size, align);
}

typedef struct Ki398Sentinel_ {
    bool arranged;
    uint32_t draw_count;
    uint32_t drawn_unarranged;
    uint32_t bad_rect;
} Ki398Sentinel_;

static LnvMeasureResult ki398_sentinel_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult m;
    (void)self;
    m.size = lnv_vec2(fminf(40.0f, c.max_width), fminf(20.0f, c.max_height));
    m.baseline = 0.0f;
    return m;
}

static void ki398_sentinel_arrange_(const LnvWidgetSelf *self, LnvRect rect)
{
    Ki398Sentinel_ *st = (Ki398Sentinel_ *)lnv_node_user(self->ui, self->node);
    (void)rect;
    if (st != NULL) st->arranged = true;
}

static void ki398_sentinel_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect rect)
{
    Ki398Sentinel_ *st = (Ki398Sentinel_ *)lnv_node_user(self->ui, self->node);
    LnvPaint p = lnv_paint_solid(lnv_color8(40u, 140u, 220u, 255u));
    if (st != NULL) {
        if (!st->arranged) st->drawn_unarranged++;
        if (!isfinite(rect.x) || !isfinite(rect.y) || !isfinite(rect.w) || !isfinite(rect.h) || rect.w < 0.0f ||
            rect.h < 0.0f) {
            st->bad_rect++;
        }
        st->draw_count++;
    }
    lnv_canvas_fill_rect(canvas, rect, &p);
}

typedef struct Ki398OomModel_ {
    LnvModel base;
    bool fail_oom;
    LnvModelChangedFn fn;
    void *fn_user;
} Ki398OomModel_;

static LnvResult ki398_model_get_(LnvModel *m, const char *path, LnvValue *out)
{
    const Ki398OomModel_ *om = (const Ki398OomModel_ *)m;
    (void)path;
    if (om->fail_oom) return LNV_ERR_OUT_OF_MEMORY;
    *out = lnv_value_string("Recovered", 9u);
    return LNV_OK;
}

static LnvResult ki398_model_set_(LnvModel *m, const char *path, const LnvValue *val)
{
    (void)m;
    (void)path;
    (void)val;
    return LNV_OK;
}

static LnvResult ki398_model_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_tok)
{
    Ki398OomModel_ *om = (Ki398OomModel_ *)m;
    (void)path;
    om->fn = fn;
    om->fn_user = user;
    *out_tok = 1u;
    return LNV_OK;
}

static void ki398_model_unsub_(LnvModel *m, uint64_t tok)
{
    Ki398OomModel_ *om = (Ki398OomModel_ *)m;
    (void)tok;
    om->fn = NULL;
    om->fn_user = NULL;
}

static const LnvModelVtbl g_ki398_oom_model_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl), ki398_model_get_, ki398_model_set_, ki398_model_sub_, ki398_model_unsub_,
};

typedef struct Ki398ListModel_ {
    LnvListModel base;
    uint32_t count;
} Ki398ListModel_;

static uint32_t ki398_lm_count_(const LnvListModel *m) { return ((const Ki398ListModel_ *)m)->count; }
static uint64_t ki398_lm_key_(const LnvListModel *m, uint32_t i) { (void)m; return (uint64_t)(i + 1u); }
static LnvResult ki398_lm_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *u, uint64_t *tok)
{
    (void)m; (void)fn; (void)u; *tok = 1u; return LNV_OK;
}
static void ki398_lm_unsub_(LnvListModel *m, uint64_t tok) { (void)m; (void)tok; }

static const LnvListModelVtbl g_ki398_lm_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl), ki398_lm_count_, ki398_lm_key_, NULL, NULL, ki398_lm_sub_, ki398_lm_unsub_,
};

static LnvResult ki398_lv_create_(LnvUi *ui, uint32_t vt, void *user, LnvNode *out)
{
    (void)user; (void)vt;
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out);
}

static void ki398_lv_bind_(LnvUi *ui, LnvNode node, const LnvListModel *m, uint32_t index, void *user)
{
    char buf[32];
    (void)m; (void)user;
    (void)snprintf(buf, sizeof(buf), "Row item #%u", (unsigned)index);
    (void)lnv_node_set_string(ui, node, LNV_PROP_TEXT, buf);
}

static LnvResult ki398_draw_frame_(LnvGpuDevice *dev, LnvRender2D *r2d, LnvGpuTexture tex, LnvUi *ui, int64_t time_ns)
{
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvResult r;
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.content_scale = 1.0f;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(255u, 255u, 255u, 255u);
    rt.time_ns = time_ns;
    r = lnv_gpu_begin_frame(dev, NULL);
    if (r != LNV_OK) return r;
    r = lnv_render2d_begin(r2d, &rt, &canvas);
    if (r != LNV_OK) {
        (void)lnv_gpu_end_frame(dev);
        return r;
    }
    r = lnv_ui_draw(ui, canvas);
    if (r == LNV_OK) r = lnv_canvas_error(canvas);
    (void)lnv_render2d_end(r2d, canvas, NULL);
    (void)lnv_gpu_end_frame(dev);
    return r;
}

static void ki398_register_sentinel_(LnvUi *ui, LnvWidgetClassId *out_id)
{
    LnvWidgetClassDesc cd;
    LnvWidgetCallbacks cb;
    memset(&cd, 0, sizeof(cd));
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.measure = ki398_sentinel_measure_;
    cb.arrange = ki398_sentinel_arrange_;
    cb.draw = ki398_sentinel_draw_;
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "Ki398Sentinel";
    cd.base = "Control";
    cd.callbacks = &cb;
    *out_id = 0u;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &cd, out_id) == LNV_OK);
}

static LnvResult ki398_bind_text_(LnvUi *ui, LnvNode node, LnvModel *model, const char *path)
{
    LnvBindingDesc bd = lnv_binding_desc_default();
    bd.model = model;
    bd.path = path;
    bd.mode = LNV_BINDING_ONE_WAY;
    return lnv_node_bind(ui, node, LNV_PROP_TEXT, &bd, NULL);
}

/* KI-398: drawing after lnv_ui_update returns LNV_ERR_OUT_OF_MEMORY mid-update must never crash,
 * read unlaid-out state, or freeze already-arranged nodes; recovery succeeds once memory returns. */
static void test_draw_after_update_oom(void)
{
    Ki398AllocState_ ast;
    LnvAllocator alloc;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx_ui = NULL;
    LnvContext *ctx_gpu = NULL;
    LnvGpuDeviceDesc gd = ui_test_gpu_desc();
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuTextureDesc td;
    LnvGpuTexture tex = {0u};
    int64_t step;
    uint32_t oom_first_seen = 0u, oom_mid_seen = 0u;

    memset(&ast, 0, sizeof(ast));
    ast.base = lnv_default_allocator();
    ast.fail_after = -1;
    memset(&alloc, 0, sizeof(alloc));
    alloc.size = (uint32_t)sizeof(alloc);
    alloc.alloc = ki398_alloc_;
    alloc.realloc = ki398_realloc_;
    alloc.free = ki398_free_;
    alloc.user = &ast;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx_gpu) == LNV_OK);
    if (lnv_gpu_device_create(ctx_gpu, &gd, &dev) != LNV_OK || lnv_render2d_create(dev, NULL, &r2d) != LNV_OK) {
        if (r2d != NULL) lnv_render2d_destroy(r2d);
        if (dev != NULL) lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx_gpu);
        return;
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 260u;
    td.height = 260u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

    cd.allocator = &alloc;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx_ui) == LNV_OK);

    /* Scenario A: first-frame OOM sweep before any node has ever been laid out. */
    for (step = 0; step < 256; ++step) {
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        LnvStore *store = NULL;
        LnvNode col = {0u}, txt = {0u}, btn = {0u}, sent = {0u}, tabs = {0u}, t0 = {0u}, t1 = {0u};
        LnvNode sp = {0u}, p0 = {0u}, p1 = {0u}, sv = {0u}, sc = {0u}, stxt = {0u}, mbox = {0u}, pop = {0u}, psent = {0u};
        LnvWidgetClassId sid;
        Ki398Sentinel_ s_main, s_pop;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvValue v;
        LnvResult ur;

        ast.fail_after = -1;
        ud.render2d = r2d;
        LNV_REQUIRE(lnv_ui_create(ctx_ui, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                    LNV_OK);
        LNV_REQUIRE(lnv_ui_enable_motion(ui) == LNV_OK);
        ki398_register_sentinel_(ui, &sid);
        LNV_REQUIRE(sid != 0u);

        LNV_REQUIRE(lnv_store_create(ctx_ui, NULL, &store) == LNV_OK);
        v = lnv_value_string("Initial bound label", 19u);
        LNV_REQUIRE(lnv_store_set(store, "label", &v) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), col) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &txt) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, txt) == LNV_OK);
        LNV_REQUIRE(ki398_bind_text_(ui, txt, lnv_store_model(store), "label") == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, btn, LNV_PROP_TEXT, "Action") == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, btn) == LNV_OK);

        memset(&s_main, 0, sizeof(s_main));
        LNV_REQUIRE(lnv_node_create(ui, sid, &sent) == LNV_OK);
        lnv_node_set_user(ui, sent, &s_main);
        LNV_REQUIRE(lnv_node_append(ui, col, sent) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TAB_VIEW, &tabs) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_length(ui, tabs, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t0) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, t0, LNV_PROP_TEXT, "Tab zero content") == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t1) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, t1, LNV_PROP_TEXT, "Tab one content") == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, tabs, t0) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, tabs, t1) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, tabs) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SPLIT_VIEW, &sp) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_length(ui, sp, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p0) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &p1) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, sp, p0) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, sp, p1) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, sp) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_length(ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &sc) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &stxt) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, stxt, LNV_PROP_TEXT, "Scrolled body text") == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, sc, stxt) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, sv, sc) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, sv) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &mbox) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_length(ui, mbox, LNV_PROP_WIDTH, lnv_length_dp(30.0f)) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_length(ui, mbox, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)) == LNV_OK);
        v = lnv_value_flags(1u);
        LNV_REQUIRE(lnv_node_set(ui, mbox, LNV_PROP_ENTER_MOTION, &v) == LNV_OK);
        LNV_REQUIRE(lnv_node_set(ui, mbox, LNV_PROP_EXIT_MOTION, &v) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_bool(ui, mbox, LNV_PROP_MOVE_MOTION, true) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, mbox) == LNV_OK);

        memset(&s_pop, 0, sizeof(s_pop));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &pop) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, sid, &psent) == LNV_OK);
        lnv_node_set_user(ui, psent, &s_pop);
        LNV_REQUIRE(lnv_node_append(ui, pop, psent) == LNV_OK);
        {
            LnvPopupDesc pd = lnv_popup_desc_default();
            pd.content = pop;
            pd.anchor = btn;
            pd.placement = LNV_POPUP_BELOW;
            LNV_REQUIRE(lnv_ui_open_popup(ui, &pd) == LNV_OK);
        }

        fi.width = 256.0f;
        fi.height = 256.0f;
        fi.content_scale = 1.0f;
        fi.time_ns = 10 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        ast.hits = 0u;
        ast.fail_after = step;
        ur = lnv_ui_update(ui);
        ast.fail_after = -1;

        if (ur == LNV_ERR_OUT_OF_MEMORY) {
            oom_first_seen++;
            LNV_CHECK_OK(ki398_draw_frame_(dev, r2d, tex, ui, fi.time_ns));
            LNV_CHECK_EQ_U64(s_main.drawn_unarranged, 0u);
            LNV_CHECK_EQ_U64(s_pop.drawn_unarranged, 0u);
            LNV_CHECK_EQ_U64(s_main.bad_rect, 0u);
            LNV_CHECK_EQ_U64(s_pop.bad_rect, 0u);

            /* Recovery once memory returns. */
            fi.time_ns = 26 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK_OK(ki398_draw_frame_(dev, r2d, tex, ui, fi.time_ns));
            LNV_CHECK(s_main.draw_count > 0u);
            LNV_CHECK(s_pop.draw_count > 0u);
        } else {
            LNV_CHECK_OK(ur);
            LNV_CHECK_OK(ki398_draw_frame_(dev, r2d, tex, ui, fi.time_ns));
            lnv_ui_destroy(ui);
            lnv_store_destroy(store);
            break;
        }

        lnv_ui_destroy(ui);
        lnv_store_destroy(store);
    }
    LNV_CHECK(oom_first_seen > 0u);

    /* Scenario B: Frame 1 succeeds, Frame 2 mutates tree/theme/text/ListView/TextArea/motion/popup/icon/tabs and OOMs. */
    for (step = 0; step < 512; ++step) {
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        LnvStore *store = NULL;
        LnvTheme *dark = NULL;
        LnvNode col = {0u}, txt = {0u}, sent_old = {0u}, sent_new = {0u}, txt_new = {0u};
        LnvNode tabs = {0u}, t0 = {0u}, t1 = {0u}, mbox = {0u}, ico = {0u}, pop = {0u}, psent = {0u};
        LnvNode tf = {0u}, ta = {0u}, lv = {0u};
        LnvWidgetClassId sid;
        Ki398Sentinel_ s_old, s_new, s_pop;
        Ki398ListModel_ lm;
        LnvListViewDelegate del = lnv_list_view_delegate_default();
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvValue v;
        LnvResult ur;
        uint8_t bmp[4u * 4u * 4u];
        LnvIconDesc idesc = lnv_icon_desc_default();

        ast.fail_after = -1;
        ud.render2d = r2d;
        LNV_REQUIRE(lnv_ui_create(ctx_ui, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(
                        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
        LNV_REQUIRE(lnv_ui_enable_motion(ui) == LNV_OK);
        ki398_register_sentinel_(ui, &sid);
        LNV_REQUIRE(sid != 0u);
        LNV_REQUIRE(lnv_theme_create_builtin(ctx_ui, LNV_BUILTIN_THEME_DARK, NULL, &dark) == LNV_OK);

        LNV_REQUIRE(lnv_store_create(ctx_ui, NULL, &store) == LNV_OK);
        v = lnv_value_string("Frame one label", 15u);
        LNV_REQUIRE(lnv_store_set(store, "label", &v) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), col) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &txt) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, txt) == LNV_OK);
        LNV_REQUIRE(ki398_bind_text_(ui, txt, lnv_store_model(store), "label") == LNV_OK);

        memset(&s_old, 0, sizeof(s_old));
        LNV_REQUIRE(lnv_node_create(ui, sid, &sent_old) == LNV_OK);
        lnv_node_set_user(ui, sent_old, &s_old);
        LNV_REQUIRE(lnv_node_append(ui, col, sent_old) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "Field 1") == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, tf) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &ta) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_length(ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(36.0f)) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, ta, LNV_PROP_TEXT, "Line A\nLine B") == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, ta) == LNV_OK);

        memset(&lm, 0, sizeof(lm));
        lm.base.vtbl = &g_ki398_lm_vtbl_;
        lm.count = 5u;
        del.create_item = ki398_lv_create_;
        del.bind_item = ki398_lv_bind_;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_dp(44.0f)) == LNV_OK);
        LNV_REQUIRE(lnv_list_view_set_delegate(ui, lv, &del) == LNV_OK);
        LNV_REQUIRE(lnv_list_view_set_model(ui, lv, &lm.base) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, lv) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TAB_VIEW, &tabs) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_length(ui, tabs, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t0) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, t0, LNV_PROP_TEXT, "Tab A") == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, tabs, t0) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, tabs) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &mbox) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_length(ui, mbox, LNV_PROP_WIDTH, lnv_length_dp(30.0f)) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_length(ui, mbox, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)) == LNV_OK);
        v = lnv_value_flags(1u);
        LNV_REQUIRE(lnv_node_set(ui, mbox, LNV_PROP_EXIT_MOTION, &v) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_bool(ui, mbox, LNV_PROP_MOVE_MOTION, true) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, mbox) == LNV_OK);

        /* Frame 1: clean update + draw. */
        fi.width = 256.0f;
        fi.height = 256.0f;
        fi.content_scale = 1.0f;
        fi.time_ns = 10 * LNV_NS_PER_MS;
        LNV_REQUIRE(lnv_ui_begin_frame(ui, &fi) == LNV_OK);
        LNV_REQUIRE(lnv_ui_update(ui) == LNV_OK);
        LNV_REQUIRE(ki398_draw_frame_(dev, r2d, tex, ui, fi.time_ns) == LNV_OK);
        LNV_REQUIRE(s_old.draw_count == 1u);

        /* Mutate before Frame 2: theme swap, new text, TextField/TextArea edits, new sentinel, new tab,
         * exit motion, bitmap icon, popup, resize. */
        LNV_REQUIRE(lnv_node_set_theme(ui, col, dark) == LNV_OK);
        v = lnv_value_string("Frame two much longer bound text to trigger re-measure", 54u);
        LNV_REQUIRE(lnv_store_set(store, "label", &v) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "Updated field text") == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, ta, LNV_PROP_TEXT, "Line 1\nLine 2\nLine 3\nLine 4") == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &txt_new) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, txt_new, LNV_PROP_TEXT, "Brand new text node on frame two") == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, txt_new) == LNV_OK);

        memset(&s_new, 0, sizeof(s_new));
        LNV_REQUIRE(lnv_node_create(ui, sid, &sent_new) == LNV_OK);
        lnv_node_set_user(ui, sent_new, &s_new);
        LNV_REQUIRE(lnv_node_append(ui, col, sent_new) == LNV_OK);

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t1) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, t1, LNV_PROP_TEXT, "Tab B added") == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, tabs, t1) == LNV_OK);

        v = lnv_value_enum(2u); /* collapsed -> triggers exit motion */
        LNV_REQUIRE(lnv_node_set(ui, mbox, LNV_PROP_VISIBILITY, &v) == LNV_OK);

        memset(bmp, 0xCC, sizeof(bmp));
        idesc.kind = LNV_ICON_BITMAP;
        idesc.rgba8_pixels = bmp;
        idesc.width = 4u;
        idesc.height = 4u;
        LNV_REQUIRE(lnv_ui_icon_register(ui, "ki398_bmp", &idesc) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ICON, &ico) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, ico, LNV_PROP_ICON_NAME, "ki398_bmp") == LNV_OK);
        LNV_REQUIRE(lnv_node_set_length(ui, ico, LNV_PROP_WIDTH, lnv_length_dp(16.0f)) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_length(ui, ico, LNV_PROP_HEIGHT, lnv_length_dp(16.0f)) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, ico) == LNV_OK);

        memset(&s_pop, 0, sizeof(s_pop));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &pop) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, sid, &psent) == LNV_OK);
        lnv_node_set_user(ui, psent, &s_pop);
        LNV_REQUIRE(lnv_node_append(ui, pop, psent) == LNV_OK);
        {
            LnvPopupDesc pd = lnv_popup_desc_default();
            pd.content = pop;
            pd.anchor = sent_old;
            pd.placement = LNV_POPUP_BELOW;
            LNV_REQUIRE(lnv_ui_open_popup(ui, &pd) == LNV_OK);
        }

        fi.width = 260.0f;
        fi.height = 260.0f;
        fi.time_ns = 26 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        ast.hits = 0u;
        ast.fail_after = step;
        ur = lnv_ui_update(ui);
        ast.fail_after = -1;

        if (ur == LNV_ERR_OUT_OF_MEMORY) {
            uint32_t before_old = s_old.draw_count;
            oom_mid_seen++;
            LNV_CHECK_OK(ki398_draw_frame_(dev, r2d, tex, ui, fi.time_ns));
            LNV_CHECK(s_old.draw_count > before_old);
            LNV_CHECK_EQ_U64(s_old.bad_rect, 0u);
            LNV_CHECK_EQ_U64(s_new.drawn_unarranged, 0u);
            LNV_CHECK_EQ_U64(s_new.bad_rect, 0u);
            LNV_CHECK_EQ_U64(s_pop.drawn_unarranged, 0u);
            LNV_CHECK_EQ_U64(s_pop.bad_rect, 0u);

            /* Sustained OOM on a second consecutive frame (also during draw) must not crash. */
            before_old = s_old.draw_count;
            fi.time_ns = 42 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            ast.fail_after = 0;
            (void)lnv_ui_update(ui);
            (void)ki398_draw_frame_(dev, r2d, tex, ui, fi.time_ns);
            ast.fail_after = -1;
            LNV_CHECK(s_old.draw_count > before_old);
            LNV_CHECK_EQ_U64(s_new.drawn_unarranged, 0u);
            LNV_CHECK_EQ_U64(s_pop.drawn_unarranged, 0u);

            /* Recovery once memory returns. */
            fi.time_ns = 58 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK_OK(ki398_draw_frame_(dev, r2d, tex, ui, fi.time_ns));
            LNV_CHECK(s_new.draw_count > 0u);
            LNV_CHECK(s_pop.draw_count > 0u);
        } else {
            LNV_CHECK_OK(ur);
            LNV_CHECK_OK(ki398_draw_frame_(dev, r2d, tex, ui, fi.time_ns));
            lnv_ui_destroy(ui);
            lnv_theme_release(dark);
            lnv_store_destroy(store);
            break;
        }

        lnv_ui_destroy(ui);
        lnv_theme_release(dark);
        lnv_store_destroy(store);
    }
    LNV_CHECK(oom_mid_seen > 0u);

    /* Scenario C: binding model always returns LNV_ERR_OUT_OF_MEMORY; the rest of the tree still draws. */
    {
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        LnvNode col = {0u}, txt = {0u}, sent = {0u};
        LnvWidgetClassId sid;
        Ki398Sentinel_ s_c;
        Ki398OomModel_ om;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();

        ast.fail_after = -1;
        ud.render2d = r2d;
        LNV_REQUIRE(lnv_ui_create(ctx_ui, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        ki398_register_sentinel_(ui, &sid);
        LNV_REQUIRE(sid != 0u);

        memset(&om, 0, sizeof(om));
        om.base.vtbl = &g_ki398_oom_model_vtbl_;
        om.fail_oom = false;

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), col) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &txt) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, txt) == LNV_OK);
        LNV_REQUIRE(ki398_bind_text_(ui, txt, &om.base, "k") == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, txt, LNV_PROP_TEXT, "Keep old") == LNV_OK);
        om.fail_oom = true;
        LNV_REQUIRE(om.fn != NULL);
        om.fn(om.fn_user, "k");

        memset(&s_c, 0, sizeof(s_c));
        LNV_REQUIRE(lnv_node_create(ui, sid, &sent) == LNV_OK);
        lnv_node_set_user(ui, sent, &s_c);
        LNV_REQUIRE(lnv_node_append(ui, col, sent) == LNV_OK);

        fi.width = 200.0f;
        fi.height = 200.0f;
        fi.content_scale = 1.0f;
        fi.time_ns = 10 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_EQ_INT(lnv_ui_update(ui), LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_OK(ki398_draw_frame_(dev, r2d, tex, ui, fi.time_ns));
        LNV_CHECK_EQ_U64(s_c.draw_count, 1u);
        LNV_CHECK_EQ_U64(s_c.drawn_unarranged, 0u);
        LNV_CHECK(strcmp(lnv_node_get_string(ui, txt, LNV_PROP_TEXT, NULL), "Keep old") == 0);

        om.fail_oom = false;
        fi.time_ns = 26 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_OK(ki398_draw_frame_(dev, r2d, tex, ui, fi.time_ns));
        LNV_CHECK(strcmp(lnv_node_get_string(ui, txt, LNV_PROP_TEXT, NULL), "Recovered") == 0);
        LNV_CHECK_EQ_U64(s_c.draw_count, 2u);

        lnv_ui_destroy(ui);
    }

    printf("  ui.draw.after_update_oom: first_oom=%u mid_oom=%u\n", (unsigned)oom_first_seen, (unsigned)oom_mid_seen);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx_ui), 0u);
    lnv_context_destroy(ctx_ui);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx_gpu), 0u);
    lnv_context_destroy(ctx_gpu);
}

LNV_TEST_SUITE(ui_binding) = {
    {"ui.binding.store_paths_prefix_and_limits", test_store_paths_prefix_and_limits},
    {"ui.binding.store_set_of_each_type", test_store_set_of_each_type},
    {"ui.binding.store_string_with_nul_bytes", test_store_string_with_nul_bytes},
    {"ui.binding.binding_queue_oom", test_binding_queue_oom},
    {"ui.binding.apply_oom", test_binding_apply_oom},
    {"ui.binding.apply_oom_leaves_the_others", test_binding_apply_oom_leaves_the_others},
    {"ui.binding.store_set_notify_oom", test_store_set_notify_oom},
    {"ui.binding.one_way_batching_two_way_converter_and_clear", test_binding_batching_two_way_converter_and_clear},
    {"ui.binding.rfc0015_paths_handlers_and_array_store", test_rfc0015_paths_handlers_and_array_store},
    {"ui.binding.reentry_convert_and_model", test_binding_reentry_convert_and_model},
    {"ui.binding.path_outlives_binding", test_binding_path_outlives_binding},
    {"ui.binding.qa_store_conic_gradient_angle", test_qa_store_conic_gradient_angle},
    {"ui.binding.rebind_preserves_old_on_failure", test_binding_rebind_preserves_old_on_failure},
    {"ui.binding.write_back_uses_clamped_value", test_binding_write_back_uses_clamped_value},
    {"ui.binding.pending_model_value_not_overwritten_during_flush",
     test_binding_pending_model_value_not_overwritten_during_flush},
    {"ui.binding.model_reject_or_modify_restores_widget", test_binding_model_reject_or_modify_restores_widget},
    {"ui.binding.write_back_oom_retries_on_update", test_binding_write_back_oom_retries_on_update},
    {"ui.binding.write_back_of_what_no_property_holds", test_binding_write_back_of_what_no_property_holds},
    {"ui.binding.rebind_out_of_memory", test_binding_rebind_out_of_memory},
    {"ui.binding.cancelled_by_what_it_calls", test_binding_cancelled_by_what_it_calls},
    {"ui.binding.other_types_and_a_node_that_leaves", test_binding_of_other_types_and_of_a_node_that_leaves},
    {"ui.binding.replaced_by_what_replacing_calls", test_binding_replaced_by_what_replacing_calls},
    {"ui.binding.random_diff_two_way_rules", test_binding_random_diff_two_way_rules},
};
LNV_TEST_SUITE_COUNT(ui_binding);

LNV_TEST_SUITE(ui_popup) = {
    {"ui.popup.placement_flip_clamp_modal_and_dismiss", test_popup_placement_flip_clamp_modal_and_dismiss},
    {"ui.popup.inheritance_theme_rtl_and_dynamic_update", test_popup_inheritance_theme_rtl_and_dynamic_update},
    {"ui.popup.below_above_begin_at_the_leading_edge", test_popup_below_above_begin_at_the_leading_edge},
    {"ui.popup.widgets_and_menu_bar_alignment_ltr_rtl", test_popup_widgets_and_menu_bar_alignment_ltr_rtl},
    {"ui.popup.disable_closes_open_popups", test_popup_disable_closes_open_popups},
    {"ui.popup.destroy_ui_while_open", test_popup_destroy_ui_while_open},
    {"ui.popup.mutually_anchored_popups_settle", test_popup_mutually_anchored_popups_settle},
};
LNV_TEST_SUITE_COUNT(ui_popup);

LNV_TEST_SUITE(ui_semantics) = {
    {"ui.semantics.derivation_hoisting_and_actions", test_semantics_derivation_hoisting_and_actions},
};
LNV_TEST_SUITE_COUNT(ui_semantics);

LNV_TEST_SUITE(ui_draw) = {
    {"ui.draw.window_chrome_inherited_prop_and_draw", test_window_chrome_inherited_prop_and_draw},
    {"ui.draw.qa_conic_gradient_angle", test_qa_draw_conic_gradient_angle},
    {"ui.draw.zorder_oom_fallback", test_draw_zorder_oom_fallback},
    {"ui.draw.after_update_oom", test_draw_after_update_oom},
};
LNV_TEST_SUITE_COUNT(ui_draw);
