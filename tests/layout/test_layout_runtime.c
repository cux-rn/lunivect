/*
 * Layout v1 runtime, bounded binding VM, differential hot reload (with OOM contract),
 * zero-allocation steady-state probe, pixel-exact .lnvl == .lnvlb offscreen Golden,
 * and 1,000-node .lnvlb instantiation benchmark tests (T3-LAY-03, RFC-0015 §3, §5, §6, §9).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/layout.h"
#include "lunivect/ui_drag.h"
#include "lnvl_binary.h"
#include "lnvl_sema.h"
#include "lnvl_syntax.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Counting / Fault-Injecting Allocator =================================================== */

typedef struct TestAllocCtx_ {
    const LnvAllocator *inner;
    uint64_t            alloc_calls;
    uint64_t            realloc_calls;
    uint64_t            free_calls;
    int64_t             fail_after; /* < 0 = disabled; 0 = fail immediately */
    bool                failed_once;
    bool                only_once;  /* what comes after the one that failed works again */
} TestAllocCtx_;

static void *ta_alloc_(void *user, size_t size, size_t align)
{
    TestAllocCtx_ *c = (TestAllocCtx_ *)user;
    if (c->fail_after >= 0) {
        if (c->fail_after == 0) {
            c->failed_once = true;
            if (c->only_once) c->fail_after = -1;
            return NULL;
        }
        c->fail_after--;
    }
    c->alloc_calls++;
    return c->inner->alloc(c->inner->user, size, align);
}

static void *ta_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    TestAllocCtx_ *c = (TestAllocCtx_ *)user;
    if (c->fail_after >= 0) {
        if (c->fail_after == 0) {
            c->failed_once = true;
            if (c->only_once) c->fail_after = -1;
            return NULL;
        }
        c->fail_after--;
    }
    c->realloc_calls++;
    return c->inner->realloc(c->inner->user, ptr, old_size, new_size, align);
}

static void ta_free_(void *user, void *ptr, size_t size, size_t align)
{
    TestAllocCtx_ *c = (TestAllocCtx_ *)user;
    c->free_calls++;
    c->inner->free(c->inner->user, ptr, size, align);
}

static void ta_init_(TestAllocCtx_ *c, LnvAllocator *al)
{
    memset(c, 0, sizeof(*c));
    c->inner = lnv_default_allocator();
    c->fail_after = -1;
    *al = lnv_allocator_init();
    al->alloc = ta_alloc_;
    al->realloc = ta_realloc_;
    al->free = ta_free_;
    al->user = c;
}

static void step_ui_(LnvUi *ui, float w, float h, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.time_ns = t_ns;
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static LnvValue mk_i32_(int32_t v)
{
    LnvValue r;
    memset(&r, 0, sizeof(r));
    r.type = LNV_VALUE_INT32;
    r.u.i = v;
    return r;
}

static LnvValue mk_f32_(float v)
{
    LnvValue r;
    memset(&r, 0, sizeof(r));
    r.type = LNV_VALUE_FLOAT;
    r.u.f = v;
    return r;
}

static LnvValue mk_bool_(bool v)
{
    LnvValue r;
    memset(&r, 0, sizeof(r));
    r.type = LNV_VALUE_BOOL;
    r.u.b = v;
    return r;
}

static LnvValue mk_str_(const char *s)
{
    LnvValue r;
    memset(&r, 0, sizeof(r));
    r.type = LNV_VALUE_STRING;
    r.u.str.ptr = s;
    r.u.str.len = strlen(s);
    return r;
}

static LnvResult compile_text_to_lnvlb_(const char *src, uint8_t **out_bytes, size_t *out_len)
{
    const LnvAllocator *al = lnv_default_allocator();
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *diags = NULL;
    LnvResult r;
    r = lnvl_parse(al, src, strlen(src), LNVL_PARSE_DEFAULT, &cst);
    if (r != LNV_OK) return r;
    r = lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    if (r != LNV_OK) return r;
    r = lnvl_binary_encode(sdoc, false, al, out_bytes, out_len);
    lnvl_sema_doc_destroy(sdoc);
    return r;
}

/* ==== Test 1: Load Text / Binary / URI, Diagnostics, Theme Builder =========================== */

static void test_load_text_binary_uri_and_theme(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDoc *bdoc = NULL;
    LnvLayoutDoc *tdoc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutDiag diag;
    LnvTheme *th = NULL;
    LnvValue tv;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    LnvFileSystem *dfs = NULL;

    static const char k_ui_src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"main\"; { Text; id = \"t\"; text = \"Hi\"; }; }\n";
    static const char k_bad_src[] =
        "--! lnvl 1\n"
        "{ Button; widht = 100; text = \"x\"; }\n";
    static const char k_theme_src[] =
        "--! lnvl 1\n"
        "{ Theme;\n"
        "    name = \"Midnight\";\n"
        "    base = \"dark\";\n"
        "    tokens = {\n"
        "        [\"color.accent\"] = \"#ff5500\";\n"
        "        [\"spacing.custom\"] = 24;\n"
        "    };\n"
        "    rules = {\n"
        "        [\"Button.primary\"] = {\n"
        "            background = theme \"color.accent\";\n"
        "            transition = { duration = \"120ms\", easing = \"easeOut\" };\n"
        "        };\n"
        "    };\n"
        "}\n";

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* Text load + retain/release. */
    ld.source_name = "res://test.lnvl";
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_ui_src, strlen(k_ui_src), &ld, &doc, &diags) == LNV_OK);
    LNV_CHECK(doc != NULL);
    LNV_CHECK_EQ_U64(lnv_layout_doc_kind(doc), LNV_LAYOUT_DOC_UI);
    lnv_layout_diag_list_destroy(diags);
    lnv_layout_doc_retain(doc);
    lnv_layout_doc_release(doc);
    lnv_layout_doc_release(doc);
    doc = NULL;

    /* Invalid text emits diagnostics with code & suggestion hint. */
    LNV_CHECK_EQ_INT(lnv_layout_load_text(ctx, k_bad_src, strlen(k_bad_src), &ld, &doc, &diags), LNV_ERR_PARSE);
    LNV_CHECK(doc == NULL);
    LNV_REQUIRE(diags != NULL && lnv_layout_diag_count(diags) >= 1u);
    LNV_CHECK_OK(lnv_layout_diag_get(diags, 0u, &diag));
    LNV_CHECK(strcmp(diag.code, "LNVL3002") == 0);
    LNV_CHECK_EQ_U64(diag.severity, LNV_LAYOUT_DIAG_ERROR);
    lnv_layout_diag_list_destroy(diags);
    diags = NULL;

    /* Binary load ignores desc->fs (even a non-NULL bogus FS is ignored per RFC-0015 §6.2). */
    LNV_REQUIRE(compile_text_to_lnvlb_(k_ui_src, &bin, &bin_len) == LNV_OK);
    {
        LnvFileSystem bogus_fs;
        LnvLayoutLoadDesc bld = lnv_layout_load_desc_default();
        memset(&bogus_fs, 0, sizeof(bogus_fs));
        bld.fs = &bogus_fs;
        LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, &bld, &bdoc, &diags) == LNV_OK);
        LNV_CHECK_EQ_U64(lnv_layout_doc_kind(bdoc), LNV_LAYOUT_DOC_UI);
        lnv_layout_diag_list_destroy(diags);
        lnv_layout_doc_release(bdoc);
    }
    /* Corrupt CRC rejected. */
    bin[bin_len - 1u] ^= 0xFFu;
    LNV_CHECK_EQ_INT(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &bdoc, &diags), LNV_ERR_INVALID_DATA);
    LNV_CHECK(bdoc == NULL);
    LNV_CHECK(lnv_layout_diag_count(diags) >= 1u);
    lnv_layout_diag_list_destroy(diags);
    lnv_free(lnv_default_allocator(), bin, bin_len, 1u);

    /* load_uri from examples/layout-demo. */
    LNV_REQUIRE(lnv_dir_file_system_create(NULL, LNV_LAYOUT_DEMO_DIR, &dfs) == LNV_OK);
    {
        LnvLayoutLoadDesc uld = lnv_layout_load_desc_default();
        uld.fs = dfs;
        LNV_REQUIRE(lnv_layout_load_uri(ctx, "res://demo.lnvl", &uld, &doc, &diags) == LNV_OK);
        LNV_CHECK_EQ_U64(lnv_layout_doc_kind(doc), LNV_LAYOUT_DOC_UI);
        lnv_layout_diag_list_destroy(diags);
        lnv_layout_doc_release(doc);
        /* Traversal rejected. */
        LNV_CHECK(lnv_layout_load_uri(ctx, "res://../secret.lnvl", &uld, &doc, &diags) != LNV_OK);
        lnv_layout_diag_list_destroy(diags);
    }
    lnv_dir_file_system_destroy(dfs);

    /* Theme doc -> lnv_layout_doc_create_theme. */
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_theme_src, strlen(k_theme_src), NULL, &tdoc, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    LNV_CHECK_EQ_U64(lnv_layout_doc_kind(tdoc), LNV_LAYOUT_DOC_THEME);
    LNV_REQUIRE(lnv_layout_doc_create_theme(tdoc, NULL, &th) == LNV_OK);
    LNV_REQUIRE(th != NULL);
    LNV_CHECK_OK(lnv_theme_token(th, "color.accent", &tv));
    LNV_CHECK_EQ_U64(tv.type, LNV_VALUE_COLOR);
    LNV_CHECK_EQ_U64(tv.u.color.r, 0xFFu);
    LNV_CHECK_EQ_U64(tv.u.color.g, 0x55u);
    LNV_CHECK_EQ_U64(tv.u.color.b, 0x00u);
    lnv_theme_release(th);
    lnv_layout_doc_release(tdoc);

    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Test 2: Binding VM (14 Pure Funcs, Limits, Fallback, Handlers, Zero-Alloc) ============= */

typedef struct EvalErrRec_ {
    uint32_t  count;
    LnvResult last_err;
} EvalErrRec_;

static void eval_err_cb_(void *user, LnvNode node, LnvPropId prop, LnvResult error, const char *message)
{
    EvalErrRec_ *r = (EvalErrRec_ *)user;
    LNV_UNUSED(node);
    LNV_UNUSED(prop);
    LNV_UNUSED(message);
    r->count++;
    r->last_err = error;
}

typedef struct HandlerState_ {
    uint32_t hits;
    bool     unregister_self;
} HandlerState_;

static void test_named_handler_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    HandlerState_ *hs = (HandlerState_ *)user;
    LNV_UNUSED(ev);
    hs->hits++;
    if (hs->unregister_self) {
        lnv_ui_unregister_handler(ui, "doAction");
    }
}

static void test_cmd_exec_(LnvUi *ui, LnvCommand cmd, void *user)
{
    uint32_t *cnt = (uint32_t *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    (*cnt)++;
}

static LnvResult test_resolve_tr_(void *user, const char *key, const LnvValue *args, uint32_t arg_count,
                                  LnvStrBuf *out_utf8)
{
    LNV_UNUSED(user);
    if (strcmp(key, "greeting") == 0 && arg_count == 1u && args[0].type == LNV_VALUE_INT32) {
        char buf[64];
        int n = snprintf(buf, sizeof(buf), "Bonjour #%d", (int)args[0].u.i);
        return lnv_strbuf_append(out_utf8, lnv_str_make(buf, (size_t)n));
    }
    return LNV_ERR_NOT_FOUND;
}

static void test_bindings_vm_limits_and_zero_alloc(void)
{
    TestAllocCtx_ tac;
    LnvAllocator al;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvStore *store = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    EvalErrRec_ err_rec;
    HandlerState_ hs;
    uint32_t cmd_hits = 0u;
    LnvCommand cmd = {0u};
    LnvCommandDesc cmdd = lnv_command_desc_default();
    LnvNode n_fmt, n_funcs, n_num, n_div, n_tw, n_tr, n_btn, n_cbtn;
    const char *s;

    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    id = \"root\";\n"
        "    { Text; id = \"t_fmt\"; text = bind \"fmt('{0}|{1}|{2}|{3}', upper(trim(name)), len(utf8s), time(sec), bytes(sz))\"; };\n"
        "    { Text; id = \"t_funcs\"; text = bind \"fmt('{0},{1},{2},{3},{4}', round(0.5), round(-0.5), floor(2.9), ceil(2.1), clamp(15, 0, 10))\"; };\n"
        "    { Slider; id = \"s_num\"; value = bind \"clamp(raw_val * 2.0, 0.0, 100.0)\"; min = 0; max = 100; };\n"
        "    { Text; id = \"t_div\"; text = bind { \"fmt('{0}', 10 / denom)\", fallback = \"SAFE\" }; };\n"
        "    { TextField; id = \"tf_tw\"; text = bind { \"note\", mode = \"twoway\" }; };\n"
        "    { Text; id = \"t_tr\"; text = tr(\"greeting\", bind \"rev\"); };\n"
        "    { Button; id = \"b_act\"; text = \"Act\"; onClick = \"doAction\"; };\n"
        "    { Button; id = \"b_cmd\"; text = \"Cmd\"; onClick = cmd \"app.ping\"; };\n"
        "}\n";

    ta_init_(&tac, &al);
    cd.allocator = &al;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    /* Populate initial model state. */
    LNV_CHECK_OK(lnv_store_set(store, "name", &(LnvValue){ .type = LNV_VALUE_STRING, .u.str = { "  hi ", 5u } }));
    LNV_CHECK_OK(lnv_store_set(store, "utf8s", &(LnvValue){ .type = LNV_VALUE_STRING, .u.str = { "\xE4\xBD\xA0\xE5\xA5\xBD!", 7u } })); /* 3 codepoints */
    LNV_CHECK_OK(lnv_store_set(store, "sec", &(LnvValue){ .type = LNV_VALUE_INT32, .u.i = 3661 }));
    LNV_CHECK_OK(lnv_store_set(store, "sz", &(LnvValue){ .type = LNV_VALUE_INT32, .u.i = 1536 }));
    LNV_CHECK_OK(lnv_store_set(store, "raw_val", &(LnvValue){ .type = LNV_VALUE_FLOAT, .u.f = 12.5f }));
    LNV_CHECK_OK(lnv_store_set(store, "denom", &(LnvValue){ .type = LNV_VALUE_INT32, .u.i = 2 }));
    LNV_CHECK_OK(lnv_store_set(store, "note", &(LnvValue){ .type = LNV_VALUE_STRING, .u.str = { "initial", 7u } }));
    LNV_CHECK_OK(lnv_store_set(store, "rev", &(LnvValue){ .type = LNV_VALUE_INT32, .u.i = 7 }));

    cmdd.name = "app.ping";
    cmdd.execute = test_cmd_exec_;
    cmdd.user = &cmd_hits;
    LNV_REQUIRE(lnv_ui_command_create(ui, &cmdd, &cmd) == LNV_OK);

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), NULL, &doc, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);

    memset(&err_rec, 0, sizeof(err_rec));
    hooks.resolve_tr = test_resolve_tr_;
    idesc.model = lnv_store_model(store);
    idesc.hooks = &hooks;
    idesc.on_eval_error = eval_err_cb_;
    idesc.user = &err_rec;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    step_ui_(ui, 640.0f, 480.0f, 16 * LNV_NS_PER_MS);

    n_fmt = lnv_ui_find(ui, (LnvNode){0}, "root/t_fmt");
    n_funcs = lnv_ui_find(ui, (LnvNode){0}, "root/t_funcs");
    n_num = lnv_ui_find(ui, (LnvNode){0}, "root/s_num");
    n_div = lnv_ui_find(ui, (LnvNode){0}, "root/t_div");
    n_tw = lnv_ui_find(ui, (LnvNode){0}, "root/tf_tw");
    n_tr = lnv_ui_find(ui, (LnvNode){0}, "root/t_tr");
    n_btn = lnv_ui_find(ui, (LnvNode){0}, "root/b_act");
    n_cbtn = lnv_ui_find(ui, (LnvNode){0}, "root/b_cmd");

    s = lnv_node_get_string(ui, n_fmt, LNV_PROP_TEXT, NULL);
    LNV_CHECK(s != NULL && strcmp(s, "HI|3|1:01:01|1.5 KiB") == 0);
    s = lnv_node_get_string(ui, n_funcs, LNV_PROP_TEXT, NULL);
    LNV_CHECK(s != NULL && strcmp(s, "1,-1,2,3,10") == 0);
    LNV_CHECK_NEAR(lnv_node_get_float(ui, n_num, LNV_PROP_VALUE), 25.0f, 1e-4f);
    LNV_CHECK_EQ_U64(lnv_node_value_source(ui, n_num, LNV_PROP_VALUE), LNV_SOURCE_BINDING);
    s = lnv_node_get_string(ui, n_div, LNV_PROP_TEXT, NULL);
    LNV_CHECK(s != NULL && strcmp(s, "5") == 0);
    s = lnv_node_get_string(ui, n_tr, LNV_PROP_TEXT, NULL);
    LNV_CHECK(s != NULL && strcmp(s, "Bonjour #7") == 0);

    /* Reactive tr update. */
    {
        LnvValue v = mk_i32_(9);
        LNV_CHECK_OK(lnv_store_set(store, "rev", &v));
        step_ui_(ui, 640.0f, 480.0f, 32 * LNV_NS_PER_MS);
        s = lnv_node_get_string(ui, n_tr, LNV_PROP_TEXT, NULL);
        LNV_CHECK(s != NULL && strcmp(s, "Bonjour #9") == 0);
    }

    /* Two-way binding: UI -> model and model -> UI. */
    LNV_CHECK_OK(lnv_node_set_string(ui, n_tw, LNV_PROP_TEXT, "edited"));
    {
        LnvValue out;
        LNV_CHECK_OK(lnv_store_get(store, "note", &out));
        LNV_CHECK(out.type == LNV_VALUE_STRING && strcmp(out.u.str.ptr, "edited") == 0);
    }

    /* Division by zero -> fallback "SAFE" + throttled on_eval_error (fires once across repeated errors). */
    {
        LnvValue z = mk_i32_(0);
        LNV_CHECK_OK(lnv_store_set(store, "denom", &z));
        step_ui_(ui, 640.0f, 480.0f, 48 * LNV_NS_PER_MS);
        s = lnv_node_get_string(ui, n_div, LNV_PROP_TEXT, NULL);
        LNV_CHECK(s != NULL && strcmp(s, "SAFE") == 0);
        LNV_CHECK_EQ_U64(err_rec.count, 1u);
        LNV_CHECK_OK(lnv_store_set(store, "denom", &z));
        step_ui_(ui, 640.0f, 480.0f, 64 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(err_rec.count, 1u); /* throttled! */
    }

    /* Named handler late registration + self-unregister inside callback + cmd dispatch. */
    memset(&hs, 0, sizeof(hs));
    hs.unregister_self = true;
    /* Unregistered before registration: safely skipped without crash. */
    LNV_CHECK_OK(lnv_ui_dispatch(ui, n_btn, LNV_UI_EVENT_CLICK, NULL));
    LNV_CHECK_EQ_U64(hs.hits, 0u);
    /* Register AFTER instantiate: works immediately, self-unregisters cleanly on first click. */
    LNV_CHECK_OK(lnv_ui_register_handler(ui, "doAction", test_named_handler_, &hs));
    LNV_CHECK_OK(lnv_ui_dispatch(ui, n_btn, LNV_UI_EVENT_CLICK, NULL));
    LNV_CHECK_EQ_U64(hs.hits, 1u);
    LNV_CHECK_OK(lnv_ui_dispatch(ui, n_btn, LNV_UI_EVENT_CLICK, NULL));
    LNV_CHECK_EQ_U64(hs.hits, 1u); /* guaranteed no further calls after unregister! */
    LNV_CHECK_OK(lnv_ui_dispatch(ui, n_cbtn, LNV_UI_EVENT_CLICK, NULL));
    LNV_CHECK_EQ_U64(cmd_hits, 1u);

    /* Steady-state numeric binding ZERO heap allocations (RFC-0015 §3.3, §9)! */
    {
        uint32_t i;
        uint64_t before_allocs, before_reallocs;
        /* Warm 1 update so dirty_bindings scratch vec is already reserved. */
        {
            LnvValue v = mk_f32_(10.0f);
            LNV_CHECK_OK(lnv_store_set(store, "raw_val", &v));
            step_ui_(ui, 640.0f, 480.0f, 80 * LNV_NS_PER_MS);
        }
        before_allocs = tac.alloc_calls;
        before_reallocs = tac.realloc_calls;
        for (i = 0u; i < 100u; ++i) {
            LnvValue v = mk_f32_((float)(i % 50u));
            LNV_CHECK_OK(lnv_store_set(store, "raw_val", &v));
            step_ui_(ui, 640.0f, 480.0f, (int64_t)(100u + i * 16u) * LNV_NS_PER_MS);
        }
        LNV_CHECK_EQ_U64(tac.alloc_calls - before_allocs, 0u);
        LNV_CHECK_EQ_U64(tac.realloc_calls - before_reallocs, 0u);
        LNV_CHECK_NEAR(lnv_node_get_float(ui, n_num, LNV_PROP_VALUE), 98.0f, 1e-4f);
    }

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_command_destroy(ui, cmd);
    lnv_ui_destroy(ui);
    lnv_store_destroy(store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Test 3: Repeat, when, Component + params + Slot + Path Lookup ========================== */

typedef struct MemFsFile_ {
    const char *path;
    const char *data;
    size_t      len;
} MemFsFile_;

typedef struct MemFsCtx_ {
    const MemFsFile_ *files;
    uint32_t          count;
} MemFsCtx_;

typedef struct MemFsOpen_ {
    const MemFsFile_ *f;
    size_t            pos;
} MemFsOpen_;

static LnvResult memfs_open_(void *user, const char *path, LnvFile **out_file)
{
    const MemFsCtx_ *mc = (const MemFsCtx_ *)user;
    uint32_t i;
    for (i = 0u; i < mc->count; ++i) {
        if (strcmp(mc->files[i].path, path) == 0) {
            MemFsOpen_ *o = (MemFsOpen_ *)malloc(sizeof(*o));
            if (o == NULL) return LNV_ERR_OUT_OF_MEMORY;
            o->f = &mc->files[i];
            o->pos = 0u;
            *out_file = (LnvFile *)o;
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult memfs_read_(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read)
{
    MemFsOpen_ *o = (MemFsOpen_ *)file;
    size_t rem;
    LNV_UNUSED(user);
    rem = o->f->len - o->pos;
    if (size > rem) size = rem;
    if (size > 0u) memcpy(dst, o->f->data + o->pos, size);
    o->pos += size;
    if (out_read != NULL) *out_read = size;
    return LNV_OK;
}

static LnvResult memfs_size_(void *user, LnvFile *file, uint64_t *out_size)
{
    MemFsOpen_ *o = (MemFsOpen_ *)file;
    LNV_UNUSED(user);
    *out_size = (uint64_t)o->f->len;
    return LNV_OK;
}

static void memfs_close_(void *user, LnvFile *file)
{
    LNV_UNUSED(user);
    free(file);
}

static void test_repeat_when_and_components(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvStore *store = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvNode root_col, banner, btn_a, btn_b, title_a, slotted;
    const char *s;

    static const char k_comp_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "    { Component;\n"
        "        name = \"ActionCard\";\n"
        "        params = { title = \"String\", accent = { type = \"String\", default = \"Go\" } };\n"
        "        { Row;\n"
        "            { Text; id = \"titleText\"; text = bind \"fmt('[{0}]', param.title)\"; };\n"
        "            { Button; id = \"actionBtn\"; text = param \"accent\"; };\n"
        "            { Slot; };\n"
        "        };\n"
        "    };\n"
        "}\n";
    static const char k_ui_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    uses = { \"res://cards.lnvl\" };\n"
        "    id = \"main\";\n"
        "    { Text; id = \"banner\"; text = \"Notice\"; when = bind \"showBanner\"; };\n"
        "    { Repeat;\n"
        "        items = bind \"tracks\";\n"
        "        key = \"id\";\n"
        "        { Text; text = bind \"fmt('{0}: {1}', index, item.name)\"; };\n"
        "    };\n"
        "    { ActionCard; id = \"cardA\"; title = \"First\"; { Text; id = \"slotChild\"; text = \"Slotted\"; }; };\n"
        "    { ActionCard; id = \"cardB\"; title = \"Second\"; accent = \"Play\"; };\n"
        "    { Text; id = \"footer\"; text = \"End\"; };\n"
        "}\n";

    MemFsFile_ files[1];
    MemFsCtx_ mctx;
    LnvFileSystem mfs;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();

    files[0].path = "cards.lnvl";
    files[0].data = k_comp_lib;
    files[0].len = strlen(k_comp_lib);
    mctx.files = files;
    mctx.count = 1u;
    mfs = lnv_file_system_init();
    mfs.open_read = memfs_open_;
    mfs.read = memfs_read_;
    mfs.file_size = memfs_size_;
    mfs.close = memfs_close_;
    mfs.user = &mctx;
    ld.fs = &mfs;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    {
        LnvValue v;
        v = mk_bool_(false); LNV_CHECK_OK(lnv_store_set(store, "showBanner", &v));
        v = mk_i32_(2);      LNV_CHECK_OK(lnv_store_set(store, "tracks.count", &v));
        v = mk_str_("a1");   LNV_CHECK_OK(lnv_store_set(store, "tracks[0].id", &v));
        v = mk_str_("Alpha");LNV_CHECK_OK(lnv_store_set(store, "tracks[0].name", &v));
        v = mk_str_("b2");   LNV_CHECK_OK(lnv_store_set(store, "tracks[1].id", &v));
        v = mk_str_("Beta"); LNV_CHECK_OK(lnv_store_set(store, "tracks[1].name", &v));
    }

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_ui_src, strlen(k_ui_src), &ld, &doc, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);

    idesc.model = lnv_store_model(store);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    step_ui_(ui, 640.0f, 480.0f, 16 * LNV_NS_PER_MS);

    root_col = lnv_layout_instance_root(inst);
    /* showBanner=false -> 2 Repeat items + cardA + cardB + 1 footer = 5 children! */
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root_col), 5u);
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "main/banner")));
    s = lnv_node_get_string(ui, lnv_node_first_child(ui, root_col), LNV_PROP_TEXT, NULL);
    LNV_CHECK(s != NULL && strcmp(s, "0: Alpha") == 0);

    /* Component param expansion, param.title in bind expression, Slot forwarding & path lookup! */
    btn_a = lnv_ui_find(ui, (LnvNode){0}, "main/cardA/actionBtn");
    btn_b = lnv_ui_find(ui, (LnvNode){0}, "main/cardB/actionBtn");
    title_a = lnv_ui_find(ui, (LnvNode){0}, "main/cardA/titleText");
    slotted = lnv_ui_find(ui, (LnvNode){0}, "main/cardA/slotChild");
    LNV_REQUIRE(!lnv_node_is_null(btn_a) && !lnv_node_is_null(btn_b) &&
                !lnv_node_is_null(title_a) && !lnv_node_is_null(slotted));
    s = lnv_node_get_string(ui, btn_a, LNV_PROP_TEXT, NULL);
    LNV_CHECK(s != NULL && strcmp(s, "Go") == 0);
    s = lnv_node_get_string(ui, btn_b, LNV_PROP_TEXT, NULL);
    LNV_CHECK(s != NULL && strcmp(s, "Play") == 0);
    s = lnv_node_get_string(ui, title_a, LNV_PROP_TEXT, NULL);
    LNV_CHECK(s != NULL && strcmp(s, "[First]") == 0);
    s = lnv_node_get_string(ui, slotted, LNV_PROP_TEXT, NULL);
    LNV_CHECK(s != NULL && strcmp(s, "Slotted") == 0);

    /* Flip showBanner=true -> banner inserted FIRST (before Repeat items), total 6 children! */
    {
        LnvValue v = mk_bool_(true);
        LNV_CHECK_OK(lnv_store_set(store, "showBanner", &v));
        step_ui_(ui, 640.0f, 480.0f, 32 * LNV_NS_PER_MS);
    }
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root_col), 6u);
    banner = lnv_ui_find(ui, (LnvNode){0}, "main/banner");
    LNV_CHECK(!lnv_node_is_null(banner));
    LNV_CHECK(lnv_node_eq(lnv_node_first_child(ui, root_col), banner));

    /* Update single row tracks[1].name and verify targeted binding updates! */
    {
        LnvValue v = mk_str_("Beta-Remastered");
        LNV_CHECK_OK(lnv_store_set(store, "tracks[1].name", &v));
        step_ui_(ui, 640.0f, 480.0f, 48 * LNV_NS_PER_MS);
        LnvNode item1 = lnv_node_next_sibling(ui, lnv_node_next_sibling(ui, banner));
        s = lnv_node_get_string(ui, item1, LNV_PROP_TEXT, NULL);
        LNV_CHECK(s != NULL && strcmp(s, "1: Beta-Remastered") == 0);
    }

    /* Shrink Repeat to 1 item -> 1 banner + 1 item + cardA + cardB + 1 footer = 5 children. */
    {
        LnvValue v = mk_i32_(1);
        LNV_CHECK_OK(lnv_store_set(store, "tracks.count", &v));
        step_ui_(ui, 640.0f, 480.0f, 64 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root_col), 5u);
    }

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);

    lnv_ui_destroy(ui);
    lnv_store_destroy(store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Test 4: Differential Hot Reload & OOM Injection Zero-UAF / Convergence Contract ======== */

static void test_hot_reload_and_oom_contract(void)
{
    TestAllocCtx_ tac;
    LnvAllocator al;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvLayoutDoc *d1 = NULL, *d2 = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutPatchStats stats;
    LnvNode tf, sv, lbl;
    const char *s;

    static const char k_v1[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    id = \"app\";\n"
        "    width = 400;\n"
        "    height = 300;\n"
        "    { TextField; id = \"input\"; placeholder = \"v1\"; width = 200; };\n"
        "    { ScrollView;\n"
        "        id = \"scroller\";\n"
        "        width = 200;\n"
        "        height = 80;\n"
        "        { Column; height = 400; { Text; id = \"inner\"; text = \"Item A\"; }; };\n"
        "    };\n"
        "    { Text; id = \"swap\"; text = \"OldLabel\"; };\n"
        "    { Text; id = \"removed\"; text = \"Bye\"; };\n"
        "}\n";

    static const char k_v2[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    id = \"app\";\n"
        "    width = 400;\n"
        "    height = 300;\n"
        "    { TextField; id = \"input\"; placeholder = \"v2\"; width = 260; };\n"
        "    { ScrollView;\n"
        "        id = \"scroller\";\n"
        "        width = 200;\n"
        "        height = 80;\n"
        "        { Column; height = 400; { Text; id = \"inner\"; text = \"Item B\"; }; };\n"
        "    };\n"
        "    { Button; id = \"swap\"; text = \"NowButton\"; };\n"
        "    { Text; id = \"added\"; text = \"Welcome\"; };\n"
        "}\n";

    ta_init_(&tac, &al);
    cd.allocator = &al;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_v1, strlen(k_v1), NULL, &d1, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_v2, strlen(k_v2), NULL, &d2, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);

    LNV_REQUIRE(lnv_layout_instantiate(ui, d1, NULL, &inst) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    /* Mutate live interactive state: TextField text + focus + ScrollView scrollOffset. */
    tf = lnv_ui_find(ui, (LnvNode){0}, "app/input");
    sv = lnv_ui_find(ui, (LnvNode){0}, "app/scroller");
    LNV_REQUIRE(!lnv_node_is_null(tf) && !lnv_node_is_null(sv));
    LNV_CHECK_OK(lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "UserTypedText"));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, sv, lnv_vec2(0.0f, 120.0f), false));
    step_ui_(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);

    /* Hot-reload patch to v2! */
    LNV_REQUIRE(lnv_layout_apply_patch(inst, d2, &stats) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 48 * LNV_NS_PER_MS);

    LNV_CHECK(stats.nodes_preserved >= 4u);
    LNV_CHECK(stats.nodes_created >= 2u);
    LNV_CHECK(stats.nodes_destroyed >= 2u);
    /* TextField handle, user text, and keyboard focus preserved! */
    LNV_CHECK(lnv_node_eq(lnv_ui_find(ui, (LnvNode){0}, "app/input"), tf));
    LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), tf));
    s = lnv_node_get_string(ui, tf, LNV_PROP_TEXT, NULL);
    LNV_CHECK(s != NULL && strcmp(s, "UserTypedText") == 0);
    s = lnv_node_get_string(ui, tf, LNV_PROP_PLACEHOLDER, NULL);
    LNV_CHECK(s != NULL && strcmp(s, "v2") == 0);
    /* ScrollView handle & scroll offset preserved! */
    {
        LnvValue so;
        LNV_CHECK(lnv_node_eq(lnv_ui_find(ui, (LnvNode){0}, "app/scroller"), sv));
        LNV_CHECK_OK(lnv_node_get(ui, sv, LNV_PROP_SCROLL_OFFSET, &so));
        LNV_CHECK_NEAR(so.u.vec2.y, 120.0f, 1.0f);
    }
    /* Class change replaced Text("swap") with Button("swap"), removed "removed", added "added". */
    lbl = lnv_ui_find(ui, (LnvNode){0}, "app/swap");
    LNV_CHECK(!lnv_node_is_null(lbl) && lnv_node_widget(ui, lbl) == LNV_WIDGET_BUTTON);
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "app/removed")));
    LNV_CHECK(!lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "app/added")));

    lnv_layout_instance_destroy(inst);
    inst = NULL;

    /* OOM Injection Contract (RFC-0015 §6.3 #7):
     * Fail at allocation #0, #1, ..., #12 during apply_patch, immediately release caller's ref to
     * new_doc, verify instance still updates with ZERO UAF, then retry and verify full convergence! */
    {
        int64_t fail_idx;
        for (fail_idx = 0; fail_idx <= 12; ++fail_idx) {
            LnvLayoutDoc *ephemeral_v2 = NULL;
            LnvResult pr;
            LNV_REQUIRE(lnv_layout_instantiate(ui, d1, NULL, &inst) == LNV_OK);
            step_ui_(ui, 400.0f, 300.0f, (int64_t)(100 + fail_idx * 32) * LNV_NS_PER_MS);

            LNV_REQUIRE(lnv_layout_load_text(ctx, k_v2, strlen(k_v2), NULL, &ephemeral_v2, &diags) == LNV_OK);
            lnv_layout_diag_list_destroy(diags);

            tac.failed_once = false;
            tac.fail_after = fail_idx;
            pr = lnv_layout_apply_patch(inst, ephemeral_v2, NULL);
            tac.fail_after = -1;

            /* Caller releases ephemeral_v2 IMMEDIATELY even after partial OOM failure! */
            lnv_layout_doc_release(ephemeral_v2);

            if (tac.failed_once) {
                LNV_CHECK(pr == LNV_ERR_OUT_OF_MEMORY);
            }
            /* Instance must remain valid & updateable without UAF! */
            step_ui_(ui, 400.0f, 300.0f, (int64_t)(116 + fail_idx * 32) * LNV_NS_PER_MS);
            /* Retrying apply_patch with d2 MUST converge cleanly to v2! */
            LNV_CHECK_OK(lnv_layout_apply_patch(inst, d2, NULL));
            step_ui_(ui, 400.0f, 300.0f, (int64_t)(124 + fail_idx * 32) * LNV_NS_PER_MS);
            LNV_CHECK(!lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "app/added")));
            LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "app/removed")));
            lnv_layout_instance_destroy(inst);
            inst = NULL;
        }
    }

    lnv_layout_doc_release(d2);
    lnv_layout_doc_release(d1);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Test 5: Pixel-Exact Offscreen Golden Equivalence (.lnvl text == .lnvlb binary) ========= */

static bool render_doc_to_rgba_(LnvContext *ctx, LnvGpuDevice *dev, LnvRender2D *r2d,
                                LnvTextEngine *te, LnvFontCollection *fc,
                                LnvLayoutDoc *doc, LnvModel *model,
                                uint32_t w, uint32_t h, uint8_t *out_rgba)
{
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuTexture tex = {0u};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer readback = {0u};
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cb = NULL;
    size_t row_bytes = ((size_t)w * 4u + 255u) & ~(size_t)255u;
    size_t total_bytes = row_bytes * (size_t)h;
    uint8_t *raw = NULL;
    uint32_t y;

    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    if (lnv_ui_create(ctx, &ud, &ui) != LNV_OK) return false;
    if (lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) != LNV_OK) {
        lnv_ui_destroy(ui);
        return false;
    }
    idesc.model = model;
    if (lnv_layout_instantiate(ui, doc, &idesc, &inst) != LNV_OK) {
        lnv_ui_destroy(ui);
        return false;
    }
    step_ui_(ui, (float)w, (float)h, 16 * LNV_NS_PER_MS);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = w;
    td.height = h;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    if (lnv_gpu_texture_create(dev, &td, NULL, &tex) != LNV_OK) goto fail;

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    if (lnv_gpu_buffer_create(dev, &bd, NULL, &readback) != LNV_OK) goto fail;

    if (lnv_gpu_begin_frame(dev, NULL) != LNV_OK) goto fail;
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(245u, 246u, 248u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = 16 * LNV_NS_PER_MS;
    if (lnv_render2d_begin(r2d, &rt, &canvas) != LNV_OK) goto fail;
    if (lnv_ui_draw(ui, canvas) != LNV_OK) {
        (void)lnv_render2d_end(r2d, canvas, NULL);
        goto fail;
    }
    if (lnv_render2d_end(r2d, canvas, NULL) != LNV_OK) goto fail;

    if (lnv_gpu_acquire_command_buffer(dev, &cb) != LNV_OK) goto fail;
    {
        LnvGpuTextureRegion region;
        memset(&region, 0, sizeof(region));
        region.width = w;
        region.height = h;
        lnv_gpu_cmd_copy_texture_to_buffer(cb, tex, &region, readback, 0u, (uint32_t)row_bytes);
    }
    if (lnv_gpu_submit(dev, cb) != LNV_OK) goto fail;
    cb = NULL;
    if (lnv_gpu_end_frame(dev) != LNV_OK) goto fail;
    if (lnv_gpu_wait_idle(dev) != LNV_OK) goto fail;

    raw = (uint8_t *)malloc(total_bytes);
    if (raw == NULL) goto fail;
    if (lnv_gpu_buffer_read(dev, readback, 0u, raw, (uint64_t)total_bytes) != LNV_OK) goto fail;
    for (y = 0u; y < h; ++y) {
        memcpy(out_rgba + (size_t)y * w * 4u, raw + (size_t)y * row_bytes, (size_t)w * 4u);
    }
    free(raw);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_layout_instance_destroy(inst);
    lnv_ui_destroy(ui);
    return true;

fail:
    free(raw);
    if (cb != NULL) (void)lnv_gpu_submit(dev, cb);
    if (readback.id != 0u) lnv_gpu_buffer_destroy(dev, readback);
    if (tex.id != 0u) lnv_gpu_texture_destroy(dev, tex);
    lnv_layout_instance_destroy(inst);
    lnv_ui_destroy(ui);
    return false;
}

static void test_golden_text_equals_binary(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvStore *store = NULL;
    LnvLayoutDoc *doc_text = NULL;
    LnvLayoutDoc *doc_bin = NULL;
    LnvLayoutDiagList *diags = NULL;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    const uint32_t W = 320u, H = 200u;
    uint8_t *img_text = NULL;
    uint8_t *img_bin = NULL;
    void *ttf_bytes = NULL;
    size_t ttf_sz = 0u;
    uint32_t non_bg = 0u, i;

    static const char k_scene[] =
        "--! lnvl 1\n"
        "{ Panel;\n"
        "    id = \"card\";\n"
        "    width = 320;\n"
        "    height = 200;\n"
        "    padding = 16;\n"
        "    background = \"#ffffff\";\n"
        "    { Column;\n"
        "        gap = 10;\n"
        "        { Text; text = bind \"fmt('Layout {0}', version)\"; fontSize = 18; foreground = \"#111827\"; };\n"
        "        { Row;\n"
        "            gap = 8;\n"
        "            { Button; text = \"Primary\"; variant = \"primary\"; };\n"
        "            { CheckBox; text = \"Enabled\"; checked = true; };\n"
        "        };\n"
        "        { ProgressBar; value = 0.65; width = 260; };\n"
        "    };\n"
        "}\n";

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
#if defined(__APPLE__) || defined(__ANDROID__)
    dd.flags = 0u;
#else
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    if (lnv_gpu_device_create(ctx, &dd, &dev) != LNV_OK || dev == NULL) {
        lnv_context_destroy(ctx);
        return; /* no GPU backend available in this build */
    }
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    {
        LnvFontSource fsrc;
        LnvFontCollectionDesc fcd;
        LNV_REQUIRE(lnv_fs_read_all(lnv_native_file_system(), LNV_LAYOUT_TEST_FONT_PATH,
                                    lnv_default_allocator(), 4u << 20, &ttf_bytes, &ttf_sz) == LNV_OK);
        memset(&fsrc, 0, sizeof(fsrc));
        memset(&fcd, 0, sizeof(fcd));
        fsrc.data = (const uint8_t *)ttf_bytes;
        fsrc.data_size = ttf_sz;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &fsrc;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    }
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);

    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    {
        LnvValue v = mk_str_("v1.0");
        LNV_CHECK_OK(lnv_store_set(store, "version", &v));
    }

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_scene, strlen(k_scene), NULL, &doc_text, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    LNV_REQUIRE(compile_text_to_lnvlb_(k_scene, &bin, &bin_len) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &doc_bin, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    lnv_free(lnv_default_allocator(), bin, bin_len, 1u);

    img_text = (uint8_t *)malloc((size_t)W * H * 4u);
    img_bin = (uint8_t *)malloc((size_t)W * H * 4u);
    LNV_REQUIRE(img_text != NULL && img_bin != NULL);

    LNV_REQUIRE(render_doc_to_rgba_(ctx, dev, r2d, te, fc, doc_text, lnv_store_model(store), W, H, img_text));
    LNV_REQUIRE(render_doc_to_rgba_(ctx, dev, r2d, te, fc, doc_bin, lnv_store_model(store), W, H, img_bin));

    /* Verify non-blank rendering AND exact bit-for-bit pixel equality between .lnvl and .lnvlb! */
    for (i = 0u; i < W * H; ++i) {
        if (img_text[i * 4u] != 255u || img_text[i * 4u + 1u] != 255u || img_text[i * 4u + 2u] != 255u) {
            non_bg++;
        }
    }
    LNV_CHECK(non_bg > 500u);
    LNV_CHECK_EQ_INT(memcmp(img_text, img_bin, (size_t)W * H * 4u), 0);

    free(img_bin);
    free(img_text);
    lnv_layout_doc_release(doc_bin);
    lnv_layout_doc_release(doc_text);
    lnv_store_destroy(store);
    lnv_render2d_destroy(r2d);
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(te);
    lnv_free(lnv_default_allocator(), ttf_bytes, ttf_sz + 1u, 1u);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Test 6: .lnvlb Load + Instantiate 1,000 Nodes Performance (<= 5 ms Release target) ===== */

static void test_perf_1000_nodes_lnvlb(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    const uint32_t n_rows = 499u; /* 1 Column + 499*(Row + Text) = 999 -> add 1 header = 1000 nodes */
    size_t cap = 64u * 1024u;
    char *src = (char *)malloc(cap);
    size_t pos = 0u;
    uint32_t i;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    int64_t t0, t1;
    double elapsed_ms;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;

    LNV_REQUIRE(src != NULL);
    pos = lnv_test_addf(src, cap, pos, "--! lnvl 1\n{ Column; id = \"root\"; { Text; text = \"Header\"; };\n");
    for (i = 0u; i < n_rows; ++i) {
        pos = lnv_test_addf(src, cap, pos,
                                "  { Row; { Text; text = \"Row %u\"; }; };\n",
                                (unsigned)i);
    }
    pos = lnv_test_addf(src, cap, pos, "}\n");

    LNV_REQUIRE(compile_text_to_lnvlb_(src, &bin, &bin_len) == LNV_OK);
    free(src);

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    t0 = lnv_time_now_ns();
    LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &doc, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, NULL, &inst) == LNV_OK);
    t1 = lnv_time_now_ns();
    elapsed_ms = (double)(t1 - t0) / 1e6;

    printf("  [perf] 1,000-node .lnvlb (%zu bytes) load + instantiate: %.2f ms\n", bin_len, elapsed_ms);
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, lnv_layout_instance_root(inst)), 1u + n_rows);
#if defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#    define LNV_RT_SANITIZED_ 1
#  endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#  define LNV_RT_SANITIZED_ 1
#endif
#if defined(NDEBUG) && !defined(LNV_RT_SANITIZED_)
    /* 02-compiler-pipeline.md §9 target: <= 5 ms Release (20 ms headroom for shared CI VMs). */
    LNV_CHECK(elapsed_ms <= 20.0);
#endif
#undef LNV_RT_SANITIZED_

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_free(lnv_default_allocator(), bin, bin_len, 1u);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Test 7: PR #119 Review Blocking Fixes (OP_INDEX_GET, Depth/Count Guards, Repeat Path) == */

static bool test_self_res_exists_(void *user, const char *rel_path)
{
    LNV_UNUSED(user);
    return rel_path != NULL && strcmp(rel_path, "self.lnvl") == 0;
}

static LnvResult test_self_res_read_(void *user, const char *rel_path, const LnvAllocator *alloc,
                                     char **out_utf8, size_t *out_len)
{
    const char *src = (const char *)user;
    size_t len;
    char *buf;
    if (rel_path == NULL || strcmp(rel_path, "self.lnvl") != 0) return LNV_ERR_NOT_FOUND;
    len = strlen(src);
    buf = (char *)lnv_alloc(alloc, len + 1u, 1u);
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(buf, src, len + 1u);
    *out_utf8 = buf;
    *out_len = len;
    return LNV_OK;
}

static void test_review_blocking_fixes(void)
{
    /* 1. OP_INDEX_GET with static suffix + DOUBLE index validation + round() / bytes() edge cases. */
    {
        static const char k_src[] =
            "--! lnvl 1\n"
            "{ Column;\n"
            "    id = \"root\";\n"
            "    { Text; id = \"t1\"; text = bind { \"tracks[sel].title\", fallback = \"NONE\" }; };\n"
            "    { Text; id = \"t2\"; text = bind { \"tracks[sel].meta[0].label\", fallback = \"NONE\" }; };\n"
            "    { Text; id = \"t_frac\"; text = bind { \"tracks[1.5].title\", fallback = \"BAD_FRAC\" }; };\n"
            "    { Text; id = \"t_huge\"; text = bind { \"tracks[1e300].title\", fallback = \"BAD_HUGE\" }; };\n"
            "    { Text; id = \"t_neg\"; text = bind { \"tracks[-1.0].title\", fallback = \"BAD_NEG\" }; };\n"
            "    { Text; id = \"t_intd\"; text = bind { \"tracks[2.0].title\", fallback = \"NONE\" }; };\n"
            "    { Text; id = \"t_rnd\"; text = bind \"fmt('{0}', round(0.49999999999999994))\"; };\n"
            "    { Text; id = \"t_b1\"; text = bind \"bytes(1048535.04)\"; };\n"
            "    { Text; id = \"t_b2\"; text = bind \"bytes(1048514.56)\"; };\n"
            "}\n";
        int pass;
        for (pass = 0; pass < 2; ++pass) {
            LnvContext *ctx = NULL;
            LnvContextDesc cd = lnv_context_desc_default();
            LnvStore *store = NULL;
            LnvUi *ui = NULL;
            LnvLayoutDoc *doc = NULL;
            LnvLayoutDiagList *diags = NULL;
            LnvLayoutInstance *inst = NULL;
            LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
            EvalErrRec_ err_rec;
            const char *s;
            LnvNode n1, n2;

            LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
            LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
            LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

            {
                LnvValue v;
                v = mk_i32_(0);      LNV_CHECK_OK(lnv_store_set(store, "sel", &v));
                v = mk_str_("Alpha");LNV_CHECK_OK(lnv_store_set(store, "tracks[0].title", &v));
                v = mk_str_("Beta"); LNV_CHECK_OK(lnv_store_set(store, "tracks[1].title", &v));
                v = mk_str_("Gamma");LNV_CHECK_OK(lnv_store_set(store, "tracks[2].title", &v));
                v = mk_str_("FLAC"); LNV_CHECK_OK(lnv_store_set(store, "tracks[0].meta[0].label", &v));
                v = mk_str_("DSD");  LNV_CHECK_OK(lnv_store_set(store, "tracks[1].meta[0].label", &v));
            }

            if (pass == 0) {
                LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), NULL, &doc, &diags) == LNV_OK);
            } else {
                uint8_t *bin = NULL;
                size_t bin_len = 0u;
                LNV_REQUIRE(compile_text_to_lnvlb_(k_src, &bin, &bin_len) == LNV_OK);
                LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &doc, &diags) == LNV_OK);
                lnv_free(lnv_default_allocator(), bin, bin_len, 1u);
            }
            lnv_layout_diag_list_destroy(diags);

            memset(&err_rec, 0, sizeof(err_rec));
            idesc.model = lnv_store_model(store);
            idesc.on_eval_error = eval_err_cb_;
            idesc.user = &err_rec;
            LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
            step_ui_(ui, 640.0f, 480.0f, 16 * LNV_NS_PER_MS);

            n1 = lnv_ui_find(ui, (LnvNode){0}, "root/t1");
            n2 = lnv_ui_find(ui, (LnvNode){0}, "root/t2");
            s = lnv_node_get_string(ui, n1, LNV_PROP_TEXT, NULL);
            LNV_CHECK(s != NULL && strcmp(s, "Alpha") == 0);
            s = lnv_node_get_string(ui, n2, LNV_PROP_TEXT, NULL);
            LNV_CHECK(s != NULL && strcmp(s, "FLAC") == 0);
            s = lnv_node_get_string(ui, lnv_ui_find(ui, (LnvNode){0}, "root/t_frac"), LNV_PROP_TEXT, NULL);
            LNV_CHECK(s != NULL && strcmp(s, "BAD_FRAC") == 0);
            s = lnv_node_get_string(ui, lnv_ui_find(ui, (LnvNode){0}, "root/t_huge"), LNV_PROP_TEXT, NULL);
            LNV_CHECK(s != NULL && strcmp(s, "BAD_HUGE") == 0);
            s = lnv_node_get_string(ui, lnv_ui_find(ui, (LnvNode){0}, "root/t_neg"), LNV_PROP_TEXT, NULL);
            LNV_CHECK(s != NULL && strcmp(s, "BAD_NEG") == 0);
            s = lnv_node_get_string(ui, lnv_ui_find(ui, (LnvNode){0}, "root/t_intd"), LNV_PROP_TEXT, NULL);
            LNV_CHECK(s != NULL && strcmp(s, "Gamma") == 0);
            s = lnv_node_get_string(ui, lnv_ui_find(ui, (LnvNode){0}, "root/t_rnd"), LNV_PROP_TEXT, NULL);
            LNV_CHECK(s != NULL && strcmp(s, "0") == 0);
            s = lnv_node_get_string(ui, lnv_ui_find(ui, (LnvNode){0}, "root/t_b1"), LNV_PROP_TEXT, NULL);
            LNV_CHECK(s != NULL && strcmp(s, "1.0 MiB") == 0);
            s = lnv_node_get_string(ui, lnv_ui_find(ui, (LnvNode){0}, "root/t_b2"), LNV_PROP_TEXT, NULL);
            LNV_CHECK(s != NULL && strcmp(s, "1023.9 KiB") == 0);
            LNV_CHECK(err_rec.count >= 3u);

            /* Switch sel 0 -> 1: both tracks[sel].title and tracks[sel].meta[0].label react. */
            {
                LnvValue v = mk_i32_(1);
                LNV_CHECK_OK(lnv_store_set(store, "sel", &v));
                step_ui_(ui, 640.0f, 480.0f, 32 * LNV_NS_PER_MS);
                s = lnv_node_get_string(ui, n1, LNV_PROP_TEXT, NULL);
                LNV_CHECK(s != NULL && strcmp(s, "Beta") == 0);
                s = lnv_node_get_string(ui, n2, LNV_PROP_TEXT, NULL);
                LNV_CHECK(s != NULL && strcmp(s, "DSD") == 0);
            }

            /* Update tracks[1].title & tracks[1].meta[0].label: propagates via `tracks` prefix boundary. */
            {
                LnvValue v1 = mk_str_("Beta-Edit");
                LnvValue v2 = mk_str_("PCM");
                LNV_CHECK_OK(lnv_store_set(store, "tracks[1].title", &v1));
                LNV_CHECK_OK(lnv_store_set(store, "tracks[1].meta[0].label", &v2));
                step_ui_(ui, 640.0f, 480.0f, 48 * LNV_NS_PER_MS);
                s = lnv_node_get_string(ui, n1, LNV_PROP_TEXT, NULL);
                LNV_CHECK(s != NULL && strcmp(s, "Beta-Edit") == 0);
                s = lnv_node_get_string(ui, n2, LNV_PROP_TEXT, NULL);
                LNV_CHECK(s != NULL && strcmp(s, "PCM") == 0);
            }

            lnv_layout_instance_destroy(inst);
            lnv_layout_doc_release(doc);
            lnv_ui_destroy(ui);
            lnv_store_destroy(store);
            LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
            lnv_context_destroy(ctx);
        }
    }

    /* 2a. Hand-crafted self-referencing component .lnvlb rejected at binary load with zero leaks. */
    {
        static const char k_lib[] =
            "--! lnvl 1\n"
            "{ Library; { Component; name = \"Self\"; { Column; { Text; text = \"x\"; }; }; }; }\n";
        static const char k_ui[] =
            "--! lnvl 1\n"
            "{ Column; uses = { \"res://self.lnvl\" }; { Self; }; }\n";
        LnvlSemaResResolver rres;
        LnvlCst *cst = NULL;
        LnvlSemaDoc *sdoc = NULL;
        LnvlSemaDiagList *sdiags = NULL;
        LnvlSemaOptions sopts;
        uint8_t *bin = NULL;
        size_t bin_len = 0u;
        const LnvAllocator *dal = lnv_default_allocator();
        TestAllocCtx_ tac;
        LnvAllocator tal;
        LnvContext *ctx = NULL;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvLayoutDoc *doc = NULL;
        LnvLayoutDiagList *diags = NULL;

        memset(&rres, 0, sizeof(rres));
        rres.user = (void *)(uintptr_t)k_lib;
        rres.exists = test_self_res_exists_;
        rres.read_all = test_self_res_read_;
        memset(&sopts, 0, sizeof(sopts));
        sopts.res_resolver = &rres;

        LNV_REQUIRE(lnvl_parse(dal, k_ui, strlen(k_ui), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
        LNV_REQUIRE(lnvl_sema_analyze(dal, cst, &sopts, &sdoc, &sdiags) == LNV_OK);
        lnvl_sema_diag_list_destroy(sdiags);
        lnvl_cst_destroy(cst);
        LNV_REQUIRE(sdoc != NULL && sdoc->comp_count == 1u);

        /* Mutate Self's child Text into COMPONENT_REF -> Self (self-cycle 0 -> 0) and encode. */
        {
            uint32_t croot = sdoc->comps[0].template_root_node;
            uint32_t cchild = sdoc->nodes[croot].first_child_idx;
            sdoc->nodes[cchild].kind = LNVL_SNODE_COMPONENT_REF;
            sdoc->nodes[cchild].sym_widget = 0u;
            sdoc->nodes[cchild].prop_count = 0u;
            LNV_REQUIRE(lnvl_binary_encode(sdoc, true, dal, &bin, &bin_len) == LNV_OK);
        }
        lnvl_sema_doc_destroy(sdoc);

        ta_init_(&tac, &tal);
        cd.allocator = &tal;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &doc, &diags), LNV_ERR_INVALID_DATA);
        LNV_CHECK(doc == NULL);
        lnv_layout_diag_list_destroy(diags);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        LNV_CHECK_EQ_U64(tac.alloc_calls, tac.free_calls);
        lnv_free(dal, bin, bin_len, 1u);
    }

    /* 2b. Acyclic component chain > LNVL_MAX_NESTING_DEPTH (256) rejected at runtime with full rollback. */
    {
        const uint32_t chain_len = 135u; /* 135 * 2 = 270 > 256 */
        size_t cap = 32u * 1024u;
        char *lib_src = (char *)malloc(cap);
        size_t pos = 0u;
        uint32_t i;
        static const char k_ui[] =
            "--! lnvl 1\n"
            "{ Column; uses = { \"res://deep.lnvl\" }; { C134; }; }\n";
        MemFsFile_ files[1];
        MemFsCtx_ mctx;
        LnvFileSystem mfs;
        LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
        TestAllocCtx_ tac;
        LnvAllocator tal;
        LnvContext *ctx = NULL;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvUi *ui = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutDiagList *diags = NULL;
        LnvLayoutInstance *inst = NULL;

        LNV_REQUIRE(lib_src != NULL);
        pos = lnv_test_addf(lib_src, cap, pos,
                                "--! lnvl 1\n{ Library;\n  { Component; name = \"C0\"; { Row; }; };\n");
        for (i = 1u; i < chain_len; ++i) {
            pos = lnv_test_addf(lib_src, cap, pos,
                                    "  { Component; name = \"C%u\"; { Column; { C%u; }; }; };\n",
                                    (unsigned)i, (unsigned)(i - 1u));
        }
        pos = lnv_test_addf(lib_src, cap, pos, "}\n");

        files[0].path = "deep.lnvl";
        files[0].data = lib_src;
        files[0].len = pos;
        mctx.files = files;
        mctx.count = 1u;
        mfs = lnv_file_system_init();
        mfs.open_read = memfs_open_;
        mfs.read = memfs_read_;
        mfs.file_size = memfs_size_;
        mfs.close = memfs_close_;
        mfs.user = &mctx;
        ld.fs = &mfs;

        ta_init_(&tac, &tal);
        cd.allocator = &tal;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_layout_load_text(ctx, k_ui, strlen(k_ui), &ld, &doc, &diags) == LNV_OK);
        lnv_layout_diag_list_destroy(diags);

        LNV_CHECK_EQ_INT(lnv_layout_instantiate(ui, doc, NULL, &inst), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(inst == NULL);
        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, lnv_ui_root(ui)), 0u);

        lnv_layout_doc_release(doc);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        LNV_CHECK_EQ_U64(tac.alloc_calls, tac.free_calls);
        free(lib_src);
    }

    /* 2c. Exponential acyclic component DAG (2^19 - 1 > 200,000 nodes) hits limit & rolls back cleanly. */
    {
        const uint32_t levels = 19u;
        size_t cap = 8u * 1024u;
        char *lib_src = (char *)malloc(cap);
        size_t pos = 0u;
        uint32_t i;
        static const char k_ui[] =
            "--! lnvl 1\n"
            "{ Column; uses = { \"res://exp.lnvl\" }; { E18; }; }\n";
        MemFsFile_ files[1];
        MemFsCtx_ mctx;
        LnvFileSystem mfs;
        LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
        TestAllocCtx_ tac;
        LnvAllocator tal;
        LnvContext *ctx = NULL;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvUi *ui = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutDiagList *diags = NULL;
        LnvLayoutInstance *inst = NULL;

        LNV_REQUIRE(lib_src != NULL);
        pos = lnv_test_addf(lib_src, cap, pos,
                                "--! lnvl 1\n{ Library;\n  { Component; name = \"E0\"; { Row; }; };\n");
        for (i = 1u; i < levels; ++i) {
            pos = lnv_test_addf(lib_src, cap, pos,
                                    "  { Component; name = \"E%u\"; { Column; { E%u; }; { E%u; }; }; };\n",
                                    (unsigned)i, (unsigned)(i - 1u), (unsigned)(i - 1u));
        }
        pos = lnv_test_addf(lib_src, cap, pos, "}\n");

        files[0].path = "exp.lnvl";
        files[0].data = lib_src;
        files[0].len = pos;
        mctx.files = files;
        mctx.count = 1u;
        mfs = lnv_file_system_init();
        mfs.open_read = memfs_open_;
        mfs.read = memfs_read_;
        mfs.file_size = memfs_size_;
        mfs.close = memfs_close_;
        mfs.user = &mctx;
        ld.fs = &mfs;

        ta_init_(&tac, &tal);
        cd.allocator = &tal;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_layout_load_text(ctx, k_ui, strlen(k_ui), &ld, &doc, &diags) == LNV_OK);
        lnv_layout_diag_list_destroy(diags);

        LNV_CHECK_EQ_INT(lnv_layout_instantiate(ui, doc, NULL, &inst), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(inst == NULL);
        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, lnv_ui_root(ui)), 0u);

        lnv_layout_doc_release(doc);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        LNV_CHECK_EQ_U64(tac.alloc_calls, tac.free_calls);
        free(lib_src);
    }

    /* 3. Repeat path exceeding LNVL_BIND_MAX_PATH_BYTES returns LNV_ERR_LIMIT_EXCEEDED with zero leaks. */
    {
        char long_path[252];
        char src[640];
        char cnt_path[264];
        TestAllocCtx_ tac;
        LnvAllocator tal;
        LnvContext *ctx = NULL;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvStore *store = NULL;
        LnvUi *ui = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutDiagList *diags = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();

        memset(long_path, 'a', 248u);
        long_path[248] = '\0'; /* 248 + ".count" = 254 <= 256, but + "[0].longkeyname" > 256! */
        snprintf(cnt_path, sizeof(cnt_path), "%s.count", long_path);
        snprintf(src, sizeof(src),
                 "--! lnvl 1\n{ Column; { Repeat; items = bind \"%s\"; key = \"longkeyname\"; { Text; text = \"x\"; }; }; }\n",
                 long_path);

        ta_init_(&tac, &tal);
        cd.allocator = &tal;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        {
            LnvValue v = mk_i32_(1);
            LNV_CHECK_OK(lnv_store_set(store, cnt_path, &v));
        }

        LNV_REQUIRE(lnv_layout_load_text(ctx, src, strlen(src), NULL, &doc, &diags) == LNV_OK);
        lnv_layout_diag_list_destroy(diags);

        idesc.model = lnv_store_model(store);
        LNV_CHECK_EQ_INT(lnv_layout_instantiate(ui, doc, &idesc, &inst), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(inst == NULL);
        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, lnv_ui_root(ui)), 0u);

        lnv_layout_doc_release(doc);
        lnv_ui_destroy(ui);
        lnv_store_destroy(store);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        LNV_CHECK_EQ_U64(tac.alloc_calls, tac.free_calls);
    }
}

/* KI-120 (11#5): theme builder must enforce hard pool ceilings & overflow-checked allocation
 * so a compact .lnvlb with many setters aliasing one large VALP_TRACKS cannot amplify memory. */
static void test_qa_theme_pool_amplification_limit(void)
{
    TestAllocCtx_ tac;
    LnvAllocator tal;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    const LnvAllocator *al = lnv_default_allocator();
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *sdiags = NULL;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    LnvLayoutDoc *ldoc = NULL;
    LnvLayoutDiagList *ldiags = NULL;
    LnvTheme *theme = NULL;
    uint32_t tracks_val_idx = UINT32_MAX;
    uint32_t i;
    static const char k_base_theme[] =
        "--! lnvl 1\n"
        "{ Theme;\n"
        "    name = \"AmpTest\";\n"
        "    rules = {\n"
        "        [\"Grid\"] = { columns = { \"1*\", \"1*\" }; };\n"
        "    };\n"
        "}\n";

    /* Parse valid base theme, expand the single VALP_TRACKS to 256 tracks and point 1200 setters at it
     * (total_tracks = 307,200 > 262,144 ceiling) in a tiny .lnvlb. */
    LNV_REQUIRE(lnvl_parse(al, k_base_theme, strlen(k_base_theme), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &sdiags) == LNV_OK);
    lnvl_sema_diag_list_destroy(sdiags);
    lnvl_cst_destroy(cst);
    LNV_REQUIRE(sdoc != NULL && sdoc->style_rule_count == 1u && sdoc->style_setter_count == 1u);

    for (i = 0u; i < sdoc->val_count; ++i) {
        if (sdoc->vals[i].kind == LNVL_VALP_TRACKS) { tracks_val_idx = i; break; }
    }
    LNV_REQUIRE(tracks_val_idx != UINT32_MAX);

    {
        const uint32_t k_tracks = 256u;
        const uint32_t k_setters = 1200u; /* 1200 * 256 = 307,200 > 262,144 */
        LnvlSemaTrack *nt = (LnvlSemaTrack *)lnv_alloc(al, (size_t)k_tracks * sizeof(*nt), LNV_ALIGNOF(LnvlSemaTrack));
        LnvlSemaStyleSetter *ns = (LnvlSemaStyleSetter *)lnv_alloc(al, (size_t)k_setters * sizeof(*ns), LNV_ALIGNOF(LnvlSemaStyleSetter));
        LNV_REQUIRE(nt != NULL && ns != NULL);
        for (i = 0u; i < k_tracks; ++i) nt[i] = sdoc->tracks[0];
        for (i = 0u; i < k_setters; ++i) {
            ns[i] = sdoc->style_setters[0];
            ns[i].val_idx = tracks_val_idx;
        }
        lnv_free(al, sdoc->tracks, (size_t)sdoc->track_cap * sizeof(*nt), LNV_ALIGNOF(LnvlSemaTrack));
        sdoc->tracks = nt;
        sdoc->track_count = k_tracks;
        sdoc->track_cap = k_tracks;
        sdoc->vals[tracks_val_idx].u.list.start = 0u;
        sdoc->vals[tracks_val_idx].u.list.count = k_tracks;

        lnv_free(al, sdoc->style_setters, (size_t)sdoc->style_setter_cap * sizeof(*ns), LNV_ALIGNOF(LnvlSemaStyleSetter));
        sdoc->style_setters = ns;
        sdoc->style_setter_count = k_setters;
        sdoc->style_setter_cap = k_setters;
        sdoc->style_rules[0].setter_start = 0u;
        sdoc->style_rules[0].setter_count = k_setters;
    }

    LNV_REQUIRE(lnvl_binary_encode(sdoc, true, al, &bin, &bin_len) == LNV_OK);
    lnvl_sema_doc_destroy(sdoc);

    ta_init_(&tac, &tal);
    cd.allocator = &tal;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &ldoc, &ldiags) == LNV_OK);
    lnv_layout_diag_list_destroy(ldiags);
    lnv_free(al, bin, bin_len, 1u);

    LNV_CHECK_EQ_INT(lnv_layout_doc_create_theme(ldoc, NULL, &theme), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(theme == NULL);
    if (theme != NULL) lnv_theme_release(theme);

    lnv_layout_doc_release(ldoc);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(tac.alloc_calls, tac.free_calls);
}

/* ==== Test 9: 11#4 tr() multiple string bindings must not alias/UAF vm.out_str =============== */

static LnvResult tr_concat_two_cb_(void *user, const char *key, const LnvValue *args, uint32_t arg_count,
                                   LnvStrBuf *out_utf8)
{
    LNV_UNUSED(user);
    LNV_UNUSED(key);
    if (arg_count != 2u || args[0].type != LNV_VALUE_STRING || args[1].type != LNV_VALUE_STRING) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (lnv_strbuf_append(out_utf8, lnv_str_make(args[0].u.str.ptr, args[0].u.str.len)) != LNV_OK) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    if (lnv_strbuf_append_char(out_utf8, '|') != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
    return lnv_strbuf_append(out_utf8, lnv_str_make(args[1].u.str.ptr, args[1].u.str.len));
}

static void test_qa_tr_multiple_string_bindings(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    { Text; id = \"msg\"; text = tr(\"greet\", bind \"a\", bind \"b\"); };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvStore *store = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    char long_b[513];
    LnvNode msg;
    const char *got;

    memset(long_b, 'B', 512u);
    long_b[512] = '\0';

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    {
        LnvValue va = mk_str_("Alice");
        LnvValue vb = mk_str_(long_b);
        LNV_CHECK_OK(lnv_store_set(store, "a", &va));
        LNV_CHECK_OK(lnv_store_set(store, "b", &vb));
    }

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), NULL, &doc, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);

    hooks.resolve_tr = tr_concat_two_cb_;
    idesc.model = lnv_store_model(store);
    idesc.hooks = &hooks;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    msg = lnv_ui_find(ui, lnv_ui_root(ui), "msg");
    LNV_REQUIRE(msg.id != 0u);
    got = lnv_node_get_string(ui, msg, LNV_PROP_TEXT, NULL);
    LNV_REQUIRE(got != NULL);
    LNV_CHECK_EQ_U64(strlen(got), 5u + 1u + 512u);
    LNV_CHECK(strncmp(got, "Alice|BBBB", 10u) == 0);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    lnv_store_destroy(store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Test 10: 11#7 set_model partial failure must not leave TWO_WAY bound to old model ====== */

static LnvResult fail_sub_model_get_(LnvModel *m, const char *path, LnvValue *out_val)
{
    LNV_UNUSED(m);
    LNV_UNUSED(path);
    LNV_UNUSED(out_val);
    return LNV_ERR_NOT_FOUND;
}

static LnvResult fail_sub_model_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user,
                                     uint64_t *out_tok)
{
    LNV_UNUSED(m);
    LNV_UNUSED(path);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    LNV_UNUSED(out_tok);
    return LNV_ERR_OUT_OF_MEMORY;
}

static void fail_sub_model_unsub_(LnvModel *m, uint64_t tok)
{
    LNV_UNUSED(m);
    LNV_UNUSED(tok);
}

static void test_qa_set_model_partial_failure_unsubs_twoway(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    { Text; id = \"lbl\"; text = bind \"title\"; };\n"
        "    { TextField; id = \"inp\"; text = bind { \"input\", mode = \"twoway\" }; };\n"
        "}\n";
    static const LnvModelVtbl k_fail_vtbl = {
        (uint32_t)sizeof(LnvModelVtbl),
        fail_sub_model_get_,
        NULL,
        fail_sub_model_sub_,
        fail_sub_model_unsub_
    };
    LnvModel fail_model;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvStore *store1 = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvNode inp;

    memset(&fail_model, 0, sizeof(fail_model));
    fail_model.vtbl = &k_fail_vtbl;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store1) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    {
        LnvValue v1 = mk_str_("hello");
        LnvValue v2 = mk_str_("initial");
        LNV_CHECK_OK(lnv_store_set(store1, "title", &v1));
        LNV_CHECK_OK(lnv_store_set(store1, "input", &v2));
    }

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), NULL, &doc, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);

    idesc.model = lnv_store_model(store1);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    /* Switching to fail_model fails on the first ONE_WAY slot, BEFORE reaching TextField's TWO_WAY slot. */
    LNV_CHECK_EQ_INT(lnv_layout_instance_set_model(inst, &fail_model), LNV_ERR_OUT_OF_MEMORY);

    /* Caller destroys old store1; TWO_WAY binding MUST already be detached from store1 (no UAF on write!). */
    lnv_store_destroy(store1);
    store1 = NULL;

    inp = lnv_ui_find(ui, lnv_ui_root(ui), "inp");
    LNV_REQUIRE(inp.id != 0u);
    LNV_CHECK_OK(lnv_node_set_string(ui, inp, LNV_PROP_TEXT, "after_old_model_freed"));
    step_ui_(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Test 11: 11#8 callback re-entrancy into destroy / apply_patch / set_model ============== */

typedef struct ReentryTrCtx_ {
    LnvLayoutInstance **inst_ptr;
    LnvLayoutDoc       *patch_doc;
    LnvModel           *alt_model;
    bool                do_destroy;
    bool                ran;
    LnvResult           patch_rc;
    LnvResult           set_model_rc;
} ReentryTrCtx_;

static LnvResult reentry_tr_cb_(void *user, const char *key, const LnvValue *args, uint32_t arg_count,
                                LnvStrBuf *out_utf8)
{
    ReentryTrCtx_ *rc = (ReentryTrCtx_ *)user;
    LNV_UNUSED(key);
    LNV_UNUSED(args);
    LNV_UNUSED(arg_count);
    if (rc != NULL && *rc->inst_ptr != NULL && !rc->ran) {
        rc->ran = true;
        rc->patch_rc = lnv_layout_apply_patch(*rc->inst_ptr, rc->patch_doc, NULL);
        rc->set_model_rc = lnv_layout_instance_set_model(*rc->inst_ptr, rc->alt_model);
        if (rc->do_destroy) {
            lnv_layout_instance_destroy(*rc->inst_ptr);
            *rc->inst_ptr = NULL;
        }
    }
    return lnv_strbuf_append_cstr(out_utf8, "ok");
}

static void test_qa_callback_reentry_destroy_patch_set_model(void)
{
    static const char k_src1[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    { Text; id = \"t\"; text = tr(\"k\", bind \"x\"); };\n"
        "}\n";
    static const char k_src2[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    { Text; id = \"t\"; text = \"patched\"; };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    TestAllocCtx_ tac;
    LnvAllocator tal;
    LnvStore *store = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc1 = NULL, *doc2 = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    ReentryTrCtx_ rctx;

    ta_init_(&tac, &tal);
    cd.allocator = &tal;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    {
        LnvValue v = mk_i32_(1);
        LNV_CHECK_OK(lnv_store_set(store, "x", &v));
    }

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src1, strlen(k_src1), NULL, &doc1, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src2, strlen(k_src2), NULL, &doc2, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);

    memset(&rctx, 0, sizeof(rctx));
    rctx.inst_ptr = &inst;
    rctx.patch_doc = doc2;
    rctx.alt_model = lnv_store_model(store);
    rctx.do_destroy = true;

    hooks.resolve_tr = reentry_tr_cb_;
    hooks.user = &rctx;
    idesc.model = lnv_store_model(store);
    idesc.hooks = &hooks;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc1, &idesc, &inst) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    /* Trigger re-evaluation during lnv_ui_update; callback tries patch, set_model, and destroy. */
    rctx.ran = false;
    {
        LnvValue v = mk_i32_(2);
        LNV_CHECK_OK(lnv_store_set(store, "x", &v));
    }
    step_ui_(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);

    LNV_CHECK(rctx.ran);
    LNV_CHECK_EQ_INT(rctx.patch_rc, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(rctx.set_model_rc, LNV_ERR_PRECONDITION);
    LNV_CHECK(inst == NULL);

    lnv_layout_doc_release(doc2);
    lnv_layout_doc_release(doc1);
    lnv_ui_destroy(ui);
    lnv_store_destroy(store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(tac.alloc_calls, tac.free_calls);
}

/* ==== Test 12: 11#9 nested component template root preserves inner params & zero leaks ======= */

static void test_qa_nested_component_root_params_scope_and_no_leak(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "    { Component;\n"
        "        name = \"Inner\";\n"
        "        params = { innerLabel = { type = \"String\", default = \"DEFAULT_INNER\" } };\n"
        "        { Text; id = \"inner_txt\"; text = bind \"param.innerLabel\"; };\n"
        "    };\n"
        "    { Component;\n"
        "        name = \"Outer\";\n"
        "        params = { outerA = \"String\", outerB = \"String\" };\n"
        "        { Inner; innerLabel = \"FROM_OUTER_PARAM\"; };\n"
        "    };\n"
        "}\n";
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    uses = { \"res://nested.lnvl\" };\n"
        "    { Outer; outerA = \"CALLER_A\"; outerB = \"CALLER_B\"; };\n"
        "}\n";
    MemFsFile_ files[1];
    MemFsCtx_ mctx;
    LnvFileSystem mfs;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    TestAllocCtx_ tac;
    LnvAllocator tal;
    LnvStore *store = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvNode txt;
    const char *got;

    files[0].path = "nested.lnvl";
    files[0].data = k_lib;
    files[0].len = strlen(k_lib);
    mctx.files = files;
    mctx.count = 1u;
    mfs = lnv_file_system_init();
    mfs.open_read = memfs_open_;
    mfs.read = memfs_read_;
    mfs.file_size = memfs_size_;
    mfs.close = memfs_close_;
    mfs.user = &mctx;
    ld.fs = &mfs;

    ta_init_(&tac, &tal);
    cd.allocator = &tal;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), &ld, &doc, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);

    idesc.model = lnv_store_model(store);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    /* Force re-evaluation via set_model to exercise inst_find_params_ after instantiation. */
    LNV_CHECK_OK(lnv_layout_instance_set_model(inst, lnv_store_model(store)));
    step_ui_(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);

    txt = lnv_ui_find(ui, lnv_ui_root(ui), "inner_txt");
    LNV_REQUIRE(txt.id != 0u);
    got = lnv_node_get_string(ui, txt, LNV_PROP_TEXT, NULL);
    LNV_REQUIRE(got != NULL);
    LNV_CHECK(strcmp(got, "FROM_OUTER_PARAM") == 0);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    lnv_store_destroy(store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(tac.alloc_calls, tac.free_calls);
}

/* [T5-QA-01 text-docs §3 #2 & 28#36] lnv_layout_load_uri must populate lnv_context_last_error
   on desc->fs == NULL, unsafe URI, and missing file; lnv_layout_diag_get must zero *out_diag on failure. */
static void test_qa_load_uri_sets_last_error_and_diag_get_zeros(void)
{
    MemFsFile_ empty_files[1];
    MemFsCtx_ mctx;
    LnvFileSystem mfs;
    LnvContext *ctx = NULL;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutDiag d;
    const char *err;

    memset(empty_files, 0, sizeof(empty_files));
    mctx.files = empty_files;
    mctx.count = 0u;
    mfs = lnv_file_system_init();
    mfs.open_read = memfs_open_;
    mfs.read = memfs_read_;
    mfs.file_size = memfs_size_;
    mfs.close = memfs_close_;
    mfs.user = &mctx;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

    /* 1. desc->fs == NULL */
    ld.fs = NULL;
    LNV_CHECK_EQ_INT(lnv_layout_load_uri(ctx, "res://hello.lnvl", &ld, &doc, &diags), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(doc == NULL);
    err = lnv_context_last_error(ctx);
    LNV_CHECK(err != NULL && err[0] != '\0');
    lnv_layout_diag_list_destroy(diags);
    diags = NULL;

    /* 2. Missing file in valid fs -> LNV_ERR_NOT_FOUND + non-empty last_error */
    lnv_context_clear_error(ctx);
    ld.fs = &mfs;
    LNV_CHECK_EQ_INT(lnv_layout_load_uri(ctx, "res://missing.lnvl", &ld, &doc, &diags), LNV_ERR_NOT_FOUND);
    LNV_CHECK(doc == NULL);
    err = lnv_context_last_error(ctx);
    LNV_CHECK(err != NULL && err[0] != '\0');
    lnv_layout_diag_list_destroy(diags);
    diags = NULL;

    /* 3. Unsafe URI traversal -> error + non-empty last_error */
    lnv_context_clear_error(ctx);
    LNV_CHECK(lnv_layout_load_uri(ctx, "res://../escape.lnvl", &ld, &doc, &diags) != LNV_OK);
    LNV_CHECK(doc == NULL);
    err = lnv_context_last_error(ctx);
    LNV_CHECK(err != NULL && err[0] != '\0');
    lnv_layout_diag_list_destroy(diags);
    diags = NULL;

    /* 4. lnv_layout_diag_get zeroes *out_diag on failure (28#36). */
    memset(&d, 0x5A, sizeof(d));
    LNV_CHECK_EQ_INT(lnv_layout_diag_get(NULL, 0u, &d), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(d.code == NULL);
    LNV_CHECK(d.message == NULL);
    LNV_CHECK_EQ_U64(d.line, 0u);

    lnv_layout_doc_release(doc);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_fuzz_when_sync_recursion_guard(void)
{
    /* Reproduces the Fuzz smoke 1/4 stack overflow (KI-299):
     * a `when` node whose child installs a TWO_WAY binding and then sets a literal value on the
     * same property triggers dep_model_changed_cb_ -> when_sync_ -> inst_build_node_ infinitely. */
#if defined(LNV_LAYOUT_FUZZ_CORPUS_DIR)
    static const char k_seed_path[] = LNV_LAYOUT_FUZZ_CORPUS_DIR "/when_sync_recursion_crash.bin";
    FILE *fp = fopen(k_seed_path, "rb");
    uint8_t *buf = NULL;
    long sz = 0;
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvValue v;
    LnvResult r;

    LNV_REQUIRE(fp != NULL);
    LNV_REQUIRE(fseek(fp, 0, SEEK_END) == 0);
    sz = ftell(fp);
    LNV_REQUIRE(sz > 0 && sz <= 131072);
    LNV_REQUIRE(fseek(fp, 0, SEEK_SET) == 0);
    buf = (uint8_t *)malloc((size_t)sz);
    LNV_REQUIRE(buf != NULL);
    LNV_REQUIRE(fread(buf, 1u, (size_t)sz, fp) == (size_t)sz);
    fclose(fp);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_INT32;
    v.u.i = 2;
    LNV_CHECK_OK(lnv_store_set(st, "count", &v));
    LNV_CHECK_OK(lnv_store_set(st, "items.count", &v));
    LNV_CHECK_OK(lnv_store_set(st, "sel", &v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = "fuzz";
    v.u.str.len = 4u;
    LNV_CHECK_OK(lnv_store_set(st, "title", &v));
    LNV_CHECK_OK(lnv_store_set(st, "items[0].name", &v));
    LNV_CHECK_OK(lnv_store_set(st, "items[1].name", &v));

    /* Match fuzz_layout_binary.c step 2: repair total_size [12..16) and CRC32C [24..28) so the
     * test reliably penetrates into instantiation/bindings even when the raw fuzz seed mutates
     * the container header. */
    if (sz >= 64) {
        uint32_t crc = 0xFFFFFFFFu;
        size_t i;
        buf[12] = (uint8_t)((uint32_t)sz & 0xFFu);
        buf[13] = (uint8_t)(((uint32_t)sz >> 8) & 0xFFu);
        buf[14] = (uint8_t)(((uint32_t)sz >> 16) & 0xFFu);
        buf[15] = (uint8_t)(((uint32_t)sz >> 24) & 0xFFu);
        buf[24] = buf[25] = buf[26] = buf[27] = 0u;
        for (i = 0u; i < (size_t)sz; ++i) {
            int b;
            crc ^= (uint32_t)buf[i];
            for (b = 0; b < 8; ++b) {
                uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
                crc = (crc >> 1) ^ (0x82F63B78u & mask);
            }
        }
        crc = ~crc;
        buf[24] = (uint8_t)(crc & 0xFFu);
        buf[25] = (uint8_t)((crc >> 8) & 0xFFu);
        buf[26] = (uint8_t)((crc >> 16) & 0xFFu);
        buf[27] = (uint8_t)((crc >> 24) & 0xFFu);
    }

    r = lnv_layout_load_binary(ctx, buf, (size_t)sz, NULL, &doc, &diags);
    lnv_layout_diag_list_destroy(diags);
    LNV_REQUIRE(r == LNV_OK && doc != NULL);
    {
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        LnvLayoutInstance *inst = NULL;
        idesc.model = lnv_store_model(st);
        if (lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK && inst != NULL) {
            step_ui_(ui, 640.0f, 480.0f, 16 * LNV_NS_PER_MS);
            (void)lnv_layout_apply_patch(inst, doc, NULL);
            lnv_layout_instance_destroy(inst);
        }
        lnv_layout_doc_release(doc);
    }

    free(buf);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
#endif
}

typedef struct Ki299WarnCapture_ {
    uint32_t warn_count;
    bool     saw_doc_name;
    char     last_msg[256];
} Ki299WarnCapture_;

static void ki299_log_write_(void *user, const LnvLogRecord *record)
{
    Ki299WarnCapture_ *cap = (Ki299WarnCapture_ *)user;
    if (cap == NULL || record == NULL || record->message == NULL) return;
    if (record->level == LNV_LOG_WARN) {
        size_t n = strlen(record->message);
        cap->warn_count++;
        if (n >= sizeof(cap->last_msg)) n = sizeof(cap->last_msg) - 1u;
        memcpy(cap->last_msg, record->message, n);
        cap->last_msg[n] = '\0';
        if (strstr(record->message, "res://cycle.lnvl") != NULL) cap->saw_doc_name = true;
    }
}

static void ki299_register_widgets_(LnvUi *ui)
{
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
}

static LnvLayoutDoc *ki299_load_doc_(LnvContext *ctx, const char *src, const LnvLayoutLoadDesc *ld, const char *label)
{
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvResult r = lnv_layout_load_text(ctx, src, strlen(src), ld, &doc, &diags);
    if (r != LNV_OK && diags != NULL) {
        LnvLayoutDiag d;
        if (lnv_layout_diag_get(diags, 0u, &d) == LNV_OK) {
            fprintf(stderr, "%s diag: %s (line %u): %s\n", label, d.code ? d.code : "",
                    (unsigned)d.line, d.message ? d.message : "");
        }
    }
    lnv_layout_diag_list_destroy(diags);
    if (r != LNV_OK) return NULL;
    return doc;
}

static void test_ki299_when_self_deactivate(void)
{
    /* when(cond) whose child two-way-binds cond and immediately writes false must finish with
     * cond == false and no mounted child subtree (not stale when_active == true). */
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    id = \"root\";\n"
        "    { Column;\n"
        "        id = \"gated\";\n"
        "        when = bind \"cond\";\n"
        "        { CheckBox;\n"
        "            id = \"cb\";\n"
        "            checked = bind { \"cond\", mode = \"twoway\" };\n"
        "            checked = false;\n"
        "        };\n"
        "    };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_bool_(true);
    LNV_CHECK_OK(lnv_store_set(st, "cond", &v));

    doc = ki299_load_doc_(ctx, k_src, NULL, "when_self");
    LNV_CHECK(doc != NULL);
    if (doc == NULL) { lnv_store_destroy(st); lnv_ui_destroy(ui); lnv_context_destroy(ctx); return; }

    idesc.model = lnv_store_model(st);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    LNV_CHECK_OK(lnv_store_get(st, "cond", &v));
    LNV_CHECK(v.type == LNV_VALUE_BOOL && !v.u.b);
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/gated")));
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/gated/cb")));

    /* Flip cond back to true: child builds, writes false, and deferred sync must unmount it. */
    v = mk_bool_(true);
    LNV_CHECK_OK(lnv_store_set(st, "cond", &v));
    LNV_CHECK_OK(lnv_store_get(st, "cond", &v));
    LNV_CHECK(v.type == LNV_VALUE_BOOL && !v.u.b);
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/gated")));
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/gated/cb")));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct Ki299SingleNotifyModel_ {
    LnvModel         base;
    LnvModel        *inner;
    LnvModelChangedFn cb_count;
    void            *user_count;
    uint64_t         tok_count;
} Ki299SingleNotifyModel_;

static LnvResult snm_get_(LnvModel *m, const char *path, LnvValue *out)
{
    Ki299SingleNotifyModel_ *s = (Ki299SingleNotifyModel_ *)m;
    return s->inner->vtbl->get(s->inner, path, out);
}

static LnvResult snm_set_(LnvModel *m, const char *path, const LnvValue *val)
{
    Ki299SingleNotifyModel_ *s = (Ki299SingleNotifyModel_ *)m;
    LnvResult r = s->inner->vtbl->set(s->inner, path, val);
    if (r == LNV_OK && strcmp(path, "items.count") == 0 && s->cb_count != NULL) {
        s->cb_count(s->user_count, path);
    }
    return r;
}

static LnvResult snm_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_tok)
{
    Ki299SingleNotifyModel_ *s = (Ki299SingleNotifyModel_ *)m;
    if (strcmp(path, "items.count") == 0) {
        s->cb_count = fn;
        s->user_count = user;
        s->tok_count = 1u;
        *out_tok = 1u;
        return LNV_OK;
    }
    return s->inner->vtbl->subscribe(s->inner, path, fn, user, out_tok);
}

static void snm_unsub_(LnvModel *m, uint64_t tok)
{
    Ki299SingleNotifyModel_ *s = (Ki299SingleNotifyModel_ *)m;
    if (tok == 1u) {
        s->cb_count = NULL;
        s->user_count = NULL;
        s->tok_count = 0u;
        return;
    }
    s->inner->vtbl->unsubscribe(s->inner, tok);
}

static void test_ki299_repeat_count_reentry(void)
{
    /* Repeat whose item mutates items.count during repeat_sync_ must drain to the final count.
     * Uses a single-notification wrapper model so Repeat isn't accidentally saved by a duplicate
     * prefix notification from LnvStore for both "items" and "items.count". */
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    id = \"root\";\n"
        "    { Repeat;\n"
        "        items = bind \"items\";\n"
        "        { Slider;\n"
        "            min = 0;\n"
        "            max = 10;\n"
        "            value = bind { \"items.count\", mode = \"twoway\" };\n"
        "            value = 1;\n"
        "        };\n"
        "    };\n"
        "}\n";
    static const LnvModelVtbl k_snm_vtbl = {
        (uint32_t)sizeof(LnvModelVtbl), snm_get_, snm_set_, snm_sub_, snm_unsub_
    };
    Ki299SingleNotifyModel_ snm;
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvNode root;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_i32_(0);
    LNV_CHECK_OK(lnv_store_set(st, "items.count", &v));

    memset(&snm, 0, sizeof(snm));
    snm.base.vtbl = &k_snm_vtbl;
    snm.inner = lnv_store_model(st);

    doc = ki299_load_doc_(ctx, k_src, NULL, "repeat_reentry");
    LNV_CHECK(doc != NULL);
    if (doc == NULL) { lnv_store_destroy(st); lnv_ui_destroy(ui); lnv_context_destroy(ctx); return; }

    idesc.model = &snm.base;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    root = lnv_layout_instance_root(inst);
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 0u);

    /* Raising items.count to 3 builds item 0, which writes items.count = 1 via two-way binding.
     * After deferred sync drains, child count MUST match final items.count (1), not 3. */
    v = mk_i32_(3);
    LNV_CHECK_OK(snm_set_(&snm.base, "items.count", &v));
    LNV_CHECK_OK(lnv_store_get(st, "items.count", &v));
    LNV_CHECK((v.type == LNV_VALUE_INT32 && v.u.i == 1) ||
              (v.type == LNV_VALUE_FLOAT && fabsf(v.u.f - 1.0f) < 0.01f));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 1u);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_ki299_nested_when_uaf_guard(void)
{
    /* Cross-node re-entrancy:
     * when B(cond_b) { when A(cond_a) { CheckBox <-> cond_b = false } }
     * Activating A destroys B (and A itself) synchronously unless structural sync is queued. */
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    id = \"root\";\n"
        "    { Column;\n"
        "        id = \"b\";\n"
        "        when = bind \"cond_b\";\n"
        "        { Column;\n"
        "            id = \"a\";\n"
        "            when = bind \"cond_a\";\n"
        "            { CheckBox;\n"
        "                id = \"cb\";\n"
        "                checked = bind { \"cond_b\", mode = \"twoway\" };\n"
        "                checked = false;\n"
        "            };\n"
        "        };\n"
        "    };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_bool_(true);
    LNV_CHECK_OK(lnv_store_set(st, "cond_b", &v));
    v = mk_bool_(false);
    LNV_CHECK_OK(lnv_store_set(st, "cond_a", &v));

    doc = ki299_load_doc_(ctx, k_src, NULL, "nested_when");
    LNV_CHECK(doc != NULL);
    if (doc == NULL) { lnv_store_destroy(st); lnv_ui_destroy(ui); lnv_context_destroy(ctx); return; }

    idesc.model = lnv_store_model(st);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    LNV_CHECK(!lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/b")));
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/b/a")));

    /* Trigger when_sync_(A) -> CheckBox sets cond_b = false -> B must deactivate without UAF. */
    v = mk_bool_(true);
    LNV_CHECK_OK(lnv_store_set(st, "cond_a", &v));
    LNV_CHECK_OK(lnv_store_get(st, "cond_b", &v));
    LNV_CHECK(v.type == LNV_VALUE_BOOL && !v.u.b);
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/b")));
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/b/a")));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_ki299_cycle_cap_warn(void)
{
    /* True toggle cycle in pure .lnvl + LnvStore (B ordered before A):
     *   A mounts on x==true  -> writes x=false (queues A), y=true (queues B) -> [A, B]
     *   Pop A: x==false -> unmounts A; Pop B: y==true -> mounts B -> writes y=false, x=true -> [B, A]
     *   Pop B: y==false -> unmounts B; Pop A: x==true -> mounts A -> ...
     * The deferred sync queue must stop at the 4096-step cap, emit WARN naming the layout doc,
     * leave the instance valid with no leak, and destroy cleanly. */
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    id = \"root\";\n"
        "    { Column;\n"
        "        id = \"b\";\n"
        "        when = bind \"y\";\n"
        "        { CheckBox; checked = bind { \"y\", mode = \"twoway\" }; checked = false; };\n"
        "        { CheckBox; checked = bind { \"x\", mode = \"twoway\" }; checked = true; };\n"
        "    };\n"
        "    { Column;\n"
        "        id = \"a\";\n"
        "        when = bind \"x\";\n"
        "        { CheckBox; checked = bind { \"x\", mode = \"twoway\" }; checked = false; };\n"
        "        { CheckBox; checked = bind { \"y\", mode = \"twoway\" }; checked = true; };\n"
        "    };\n"
        "}\n";
    Ki299WarnCapture_ cap;
    LnvLogSink sink = lnv_log_sink_init();
    LnvContextDesc cd = lnv_context_desc_default();
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvValue v;

    memset(&cap, 0, sizeof(cap));
    sink.write = ki299_log_write_;
    sink.user = &cap;
    sink.min_level = LNV_LOG_WARN;
    cd.log = &sink;
    ld.source_name = "res://cycle.lnvl";

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_bool_(true);
    LNV_CHECK_OK(lnv_store_set(st, "x", &v));
    v = mk_bool_(false);
    LNV_CHECK_OK(lnv_store_set(st, "y", &v));

    doc = ki299_load_doc_(ctx, k_src, &ld, "cycle");
    LNV_CHECK(doc != NULL);
    if (doc == NULL) { lnv_store_destroy(st); lnv_ui_destroy(ui); lnv_context_destroy(ctx); return; }

    idesc.model = lnv_store_model(st);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    LNV_CHECK(cap.warn_count > 0u);
    LNV_CHECK(cap.saw_doc_name);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_ki299_prop_cb_sync_guard(void)
{
    /* Verify PROP/TR callbacks cannot trigger synchronous UAF:
     * 1) Attempt a single widget property with both a one-way bind to src and a two-way bind to flag.
     * 2) Valid when(flag) { CheckBox { checked = bind "src" } } flushes cleanly via dirty_bindings and
     *    tears down cleanly when flag becomes false (under ASan/LSan). */
    static const char k_dual_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    id = \"root\";\n"
        "    { Column;\n"
        "        id = \"gated\";\n"
        "        when = bind \"flag\";\n"
        "        { CheckBox;\n"
        "            id = \"cb\";\n"
        "            checked = bind \"src\";\n"
        "            checked = bind { \"flag\", mode = \"twoway\" };\n"
        "        };\n"
        "    };\n"
        "}\n";
    static const char k_valid_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    id = \"root\";\n"
        "    { Column;\n"
        "        id = \"gated\";\n"
        "        when = bind \"flag\";\n"
        "        { CheckBox;\n"
        "            id = \"cb\";\n"
        "            checked = bind \"src\";\n"
        "        };\n"
        "    };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_bool_(true);
    LNV_CHECK_OK(lnv_store_set(st, "flag", &v));
    v = mk_bool_(false);
    LNV_CHECK_OK(lnv_store_set(st, "src", &v));

    /* If dual binding parses, instantiating and mutating src must remain memory-safe. */
    doc = ki299_load_doc_(ctx, k_dual_src, NULL, "prop_cb_dual");
    if (doc != NULL) {
        idesc.model = lnv_store_model(st);
        if (lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK) {
            v = mk_bool_(true);
            LNV_CHECK_OK(lnv_store_set(st, "src", &v));
            step_ui_(ui, 400.0f, 300.0f, 16000000);
            lnv_layout_instance_destroy(inst);
            inst = NULL;
        }
        lnv_layout_doc_release(doc);
        doc = NULL;
    }

    v = mk_bool_(true);
    LNV_CHECK_OK(lnv_store_set(st, "flag", &v));
    v = mk_bool_(false);
    LNV_CHECK_OK(lnv_store_set(st, "src", &v));

    doc = ki299_load_doc_(ctx, k_valid_src, NULL, "prop_cb_valid");
    LNV_CHECK(doc != NULL);
    if (doc != NULL) {
        LnvNode cb;
        idesc = lnv_layout_instantiate_desc_default();
        idesc.model = lnv_store_model(st);
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
        cb = lnv_ui_find(ui, (LnvNode){0}, "root/gated/cb");
        LNV_CHECK(!lnv_node_is_null(cb));
        v = mk_bool_(true);
        LNV_CHECK_OK(lnv_store_set(st, "src", &v));
        step_ui_(ui, 400.0f, 300.0f, 32000000);
        LNV_CHECK(lnv_node_get_bool(ui, cb, LNV_PROP_CHECKED));
        v = mk_bool_(false);
        LNV_CHECK_OK(lnv_store_set(st, "flag", &v));
        LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/gated")));
        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc);
    }

    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Batch 4 Regression Tests (44-A..M, 44-S) =============================================== */

typedef struct B4TrackAlloc_ {
    const LnvAllocator *inner;
    int64_t             fail_after;
    bool                failed_once;
    uint32_t            size_mismatches;
    uint64_t            total_alloc_bytes;
    uint64_t            max_alloc_size;
    uint64_t            alloc_calls;
} B4TrackAlloc_;

static void *b4_alloc_(void *user, size_t size, size_t align)
{
    B4TrackAlloc_ *t = (B4TrackAlloc_ *)user;
    void *p;
    size_t hdr_sz = (align < sizeof(size_t) * 2u) ? sizeof(size_t) * 2u : align;
    if (t->fail_after >= 0) {
        if (t->fail_after == 0) { t->failed_once = true; return NULL; }
        t->fail_after--;
    }
    p = t->inner->alloc(t->inner->user, size + hdr_sz, align < LNV_ALIGNOF(size_t) ? LNV_ALIGNOF(size_t) : align);
    if (p == NULL) return NULL;
    ((size_t *)p)[0] = size;
    ((size_t *)p)[1] = hdr_sz;
    t->alloc_calls++;
    t->total_alloc_bytes += (uint64_t)size;
    if ((uint64_t)size > t->max_alloc_size) t->max_alloc_size = (uint64_t)size;
    return (char *)p + hdr_sz;
}

static void *b4_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    B4TrackAlloc_ *t = (B4TrackAlloc_ *)user;
    void *np;
    if (ptr == NULL) return b4_alloc_(user, new_size, align);
    if (new_size == 0u) {
        size_t hdr_sz = (align < sizeof(size_t) * 2u) ? sizeof(size_t) * 2u : align;
        size_t *h = (size_t *)((char *)ptr - hdr_sz);
        if (h[0] != old_size) t->size_mismatches++;
        t->inner->free(t->inner->user, h, h[0] + h[1], align < LNV_ALIGNOF(size_t) ? LNV_ALIGNOF(size_t) : align);
        return NULL;
    }
    np = b4_alloc_(user, new_size, align);
    if (np == NULL) return NULL;
    memcpy(np, ptr, old_size < new_size ? old_size : new_size);
    {
        size_t hdr_sz = (align < sizeof(size_t) * 2u) ? sizeof(size_t) * 2u : align;
        size_t *h = (size_t *)((char *)ptr - hdr_sz);
        if (h[0] != old_size) t->size_mismatches++;
        t->inner->free(t->inner->user, h, h[0] + h[1], align < LNV_ALIGNOF(size_t) ? LNV_ALIGNOF(size_t) : align);
    }
    return np;
}

static void b4_free_(void *user, void *ptr, size_t size, size_t align)
{
    B4TrackAlloc_ *t = (B4TrackAlloc_ *)user;
    size_t hdr_sz = (align < sizeof(size_t) * 2u) ? sizeof(size_t) * 2u : align;
    size_t *h;
    if (ptr == NULL) return;
    h = (size_t *)((char *)ptr - hdr_sz);
    if (h[0] != size) t->size_mismatches++;
    t->inner->free(t->inner->user, h, h[0] + h[1], align < LNV_ALIGNOF(size_t) ? LNV_ALIGNOF(size_t) : align);
}

static void b4_alloc_init_(B4TrackAlloc_ *t, LnvAllocator *al)
{
    memset(t, 0, sizeof(*t));
    t->inner = lnv_default_allocator();
    t->fail_after = -1;
    *al = lnv_allocator_init();
    al->alloc = b4_alloc_;
    al->realloc = b4_realloc_;
    al->free = b4_free_;
    al->user = t;
}

typedef struct B4CountModel_ {
    LnvModel           base;
    LnvModel          *inner;
    uint32_t           sub_calls;
    uint32_t           unsub_calls;
    uint32_t           dup_sub_detect;
    uint64_t           next_tok;
    uint64_t           active_toks[128];
    LnvModelChangedFn  active_fns[128];
    void              *active_users[128];
    char               active_paths[128][64];
    bool               destroy_on_unsub;
    LnvLayoutInstance *inst;
} B4CountModel_;

static LnvResult b4cm_get_(LnvModel *m, const char *path, LnvValue *out)
{
    return ((B4CountModel_ *)m)->inner->vtbl->get(((B4CountModel_ *)m)->inner, path, out);
}

static LnvResult b4cm_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_tok)
{
    B4CountModel_ *c = (B4CountModel_ *)m;
    uint32_t i;
    for (i = 0u; i < 128u; ++i) {
        if (c->active_toks[i] != 0u && c->active_fns[i] == fn && c->active_users[i] == user &&
            strcmp(c->active_paths[i], path) == 0) {
            c->dup_sub_detect++;
        }
    }
    for (i = 0u; i < 128u; ++i) {
        if (c->active_toks[i] == 0u) {
            uint64_t tok = ++c->next_tok;
            c->active_toks[i] = tok;
            c->active_fns[i] = fn;
            c->active_users[i] = user;
            snprintf(c->active_paths[i], sizeof(c->active_paths[i]), "%s", path);
            c->sub_calls++;
            *out_tok = tok;
            return LNV_OK;
        }
    }
    return LNV_ERR_LIMIT_EXCEEDED;
}

static void b4cm_unsub_(LnvModel *m, uint64_t tok)
{
    B4CountModel_ *c = (B4CountModel_ *)m;
    uint32_t i;
    for (i = 0u; i < 128u; ++i) {
        if (c->active_toks[i] == tok && tok != 0u) {
            c->active_toks[i] = 0u;
            c->active_fns[i] = NULL;
            c->active_users[i] = NULL;
            c->active_paths[i][0] = '\0';
            c->unsub_calls++;
            break;
        }
    }
    if (c->destroy_on_unsub && c->inst != NULL) {
        c->destroy_on_unsub = false;
        lnv_layout_instance_destroy(c->inst);
    }
}

static void test_b4_a_set_model_no_double_sub(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Text; id = \"t\"; when = bind \"show\"; text = bind \"msg\"; }\n"
        "}\n";
    static const LnvModelVtbl k_vtbl = {
        (uint32_t)sizeof(LnvModelVtbl), b4cm_get_, NULL, b4cm_sub_, b4cm_unsub_
    };
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    B4CountModel_ cm;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_bool_(true); LNV_CHECK_OK(lnv_store_set(st, "show", &v));
    v = mk_str_("hi");  LNV_CHECK_OK(lnv_store_set(st, "msg", &v));
    memset(&cm, 0, sizeof(cm));
    cm.base.vtbl = &k_vtbl;
    cm.inner = lnv_store_model(st);

    doc = ki299_load_doc_(ctx, k_src, NULL, "b4_a");
    LNV_REQUIRE(doc != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, NULL, &inst) == LNV_OK);
    LNV_CHECK_OK(lnv_layout_instance_set_model(inst, &cm.base));
    LNV_CHECK_EQ_U64(cm.dup_sub_detect, 0u);
    lnv_layout_instance_destroy(inst);
    LNV_CHECK_EQ_U64(cm.sub_calls, cm.unsub_calls);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

typedef struct B4TrReentry_ {
    LnvStore *st;
    bool      armed;
    bool      fired;
    bool      emit_nul;
} B4TrReentry_;

static LnvResult b4_resolve_tr_(void *user, const char *key, const LnvValue *args, uint32_t arg_count, LnvStrBuf *out)
{
    B4TrReentry_ *tr = (B4TrReentry_ *)user;
    LNV_UNUSED(args); LNV_UNUSED(arg_count);
    if (tr->emit_nul && strcmp(key, "nul_key") == 0) {
        return lnv_strbuf_append(out, lnv_str_make("a\0b", 3u));
    }
    if (tr->armed && strcmp(key, "trig") == 0 && !tr->fired) {
        LnvValue v;
        tr->fired = true;
        v = mk_bool_(false);
        (void)lnv_store_set(tr->st, "show", &v);
        v = mk_str_("updated");
        (void)lnv_store_set(tr->st, "other", &v);
    }
    return lnv_strbuf_append_cstr(out, key);
}

typedef struct B4ErrReentry_ {
    LnvStore *st;
    bool      armed;
    bool      fired;
    LnvResult last_err;
} B4ErrReentry_;

static void b4_err_reentry_cb_(void *user, LnvNode node, LnvPropId prop, LnvResult err, const char *msg)
{
    B4ErrReentry_ *er = (B4ErrReentry_ *)user;
    LNV_UNUSED(node); LNV_UNUSED(prop); LNV_UNUSED(msg);
    er->last_err = err;
    if (er->armed && !er->fired) {
        LnvValue v;
        er->fired = true;
        v = mk_bool_(false);
        (void)lnv_store_set(er->st, "show_e", &v);
        v = mk_str_("err_updated");
        (void)lnv_store_set(er->st, "other_e", &v);
    }
}

static void test_b4_b_proxy_get_tr_reentry(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Text; id = \"other_t\"; text = bind \"other\"; };\n"
        "  { Text; id = \"gated\"; when = bind \"show\"; text = tr(\"trig\", bind \"x\"); };\n"
        "  { Text; id = \"other_e\"; text = bind \"other_e\"; };\n"
        "  { Text; id = \"gated_e\"; when = bind \"show_e\"; text = bind \"10 / denom\"; };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    B4TrReentry_ tr;
    B4ErrReentry_ er;
    LnvNode ot, oe;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_bool_(true); LNV_CHECK_OK(lnv_store_set(st, "show", &v));
    v = mk_str_("init"); LNV_CHECK_OK(lnv_store_set(st, "other", &v));
    v = mk_str_("p0"); LNV_CHECK_OK(lnv_store_set(st, "x", &v));
    v = mk_bool_(true); LNV_CHECK_OK(lnv_store_set(st, "show_e", &v));
    v = mk_str_("init_e"); LNV_CHECK_OK(lnv_store_set(st, "other_e", &v));
    v = mk_i32_(2); LNV_CHECK_OK(lnv_store_set(st, "denom", &v));
    memset(&tr, 0, sizeof(tr));
    tr.st = st;
    memset(&er, 0, sizeof(er));
    er.st = st;
    hooks.resolve_tr = b4_resolve_tr_;
    hooks.user = &tr;
    idesc.model = lnv_store_model(st);
    idesc.hooks = &hooks;
    idesc.on_eval_error = b4_err_reentry_cb_;
    idesc.user = &er;

    doc = ki299_load_doc_(ctx, k_src, NULL, "b4_b");
    LNV_REQUIRE(doc != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 16000000);
    LNV_CHECK(!lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/gated")));
    LNV_CHECK(!lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/gated_e")));

    /* Variant 1: TR binding goes through proxy_model_get_ during lnv_ui_update and destroys its own slot. */
    tr.armed = true;
    v = mk_str_("p1"); LNV_CHECK_OK(lnv_store_set(st, "x", &v));
    step_ui_(ui, 400.0f, 300.0f, 32000000);
    LNV_CHECK(tr.fired);
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/gated")));
    ot = lnv_ui_find(ui, (LnvNode){0}, "root/other_t");
    LNV_REQUIRE(!lnv_node_is_null(ot));
    LNV_CHECK_OK(lnv_node_get(ui, ot, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 7u && memcmp(v.u.str.ptr, "updated", 7u) == 0);

    /* Variant 2: on_eval_error inside proxy_model_get_ destroys its own slot and updates sibling. */
    er.armed = true;
    v = mk_i32_(0); LNV_CHECK_OK(lnv_store_set(st, "denom", &v));
    step_ui_(ui, 400.0f, 300.0f, 48000000);
    LNV_CHECK(er.fired);
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/gated_e")));
    oe = lnv_ui_find(ui, (LnvNode){0}, "root/other_e");
    LNV_REQUIRE(!lnv_node_is_null(oe));
    LNV_CHECK_OK(lnv_node_get(ui, oe, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 11u && memcmp(v.u.str.ptr, "err_updated", 11u) == 0);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_c_repeat_zero_children_lnvlb(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; { Repeat; items = bind \"items\"; { Text; text = \"x\"; } } }\n";
    const LnvAllocator *al = lnv_default_allocator();
    LnvContext *ctx = NULL;
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *diags = NULL;
    LnvLayoutDiagList *ldiags = NULL;
    LnvLayoutDoc *bdoc = NULL;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    uint32_t i;
    bool mutated = false;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnvl_parse(al, k_src, strlen(k_src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    for (i = 0u; i < sdoc->node_count; ++i) {
        if (sdoc->nodes[i].kind == LNVL_SNODE_REPEAT && sdoc->nodes[i].child_count == 1u) {
            uint32_t ch = sdoc->nodes[i].first_child_idx;
            sdoc->nodes[i].child_count = 0u;
            sdoc->nodes[i].first_child_idx = UINT32_MAX;
            sdoc->nodes[ch].parent_idx = UINT32_MAX;
            mutated = true;
            break;
        }
    }
    LNV_REQUIRE(mutated);
    LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
    lnvl_sema_doc_destroy(sdoc);

    LNV_CHECK_EQ_INT(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &bdoc, &ldiags), LNV_ERR_INVALID_DATA);
    LNV_CHECK(bdoc == NULL);
    if (bdoc != NULL) lnv_layout_doc_release(bdoc);
    lnv_layout_diag_list_destroy(ldiags);
    lnv_free(al, bin, bin_len, 1u);
    lnv_context_destroy(ctx);
}

static void test_b4_d_reorder_multi_ui_and_self_patch(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Repeat; items = bind \"items\"; key = \"id\"; { Text; text = bind \"item.name\"; }; };\n"
        "  { Text; id = \"footer\"; text = \"END\"; };\n"
        "}\n";
    static const char k_nested[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Repeat; items = bind \"groups\"; key = \"id\";\n"
        "    { Repeat; items = bind \"item.subs\"; key = \"sid\"; { Text; text = bind \"item.label\"; }; };\n"
        "  };\n"
        "  { Text; id = \"footer\"; text = \"END\"; };\n"
        "}\n";
    static const char *const k_exp1[4] = { "A", "B", "C", "END" };
    static const char *const k_exp2[7] = { "C0", "C1", "A0", "A1", "B0", "B1", "END" };
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *d1 = NULL, *d2 = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvNode root, footer;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_i32_(3); LNV_CHECK_OK(lnv_store_set(st, "items.count", &v));
    v = mk_str_("a"); LNV_CHECK_OK(lnv_store_set(st, "items[0].id", &v));
    v = mk_str_("A"); LNV_CHECK_OK(lnv_store_set(st, "items[0].name", &v));
    v = mk_str_("b"); LNV_CHECK_OK(lnv_store_set(st, "items[1].id", &v));
    v = mk_str_("B"); LNV_CHECK_OK(lnv_store_set(st, "items[1].name", &v));
    v = mk_str_("c"); LNV_CHECK_OK(lnv_store_set(st, "items[2].id", &v));
    v = mk_str_("C"); LNV_CHECK_OK(lnv_store_set(st, "items[2].name", &v));
    idesc.model = lnv_store_model(st);

    d1 = ki299_load_doc_(ctx, k_src, NULL, "b4_d1");
    d2 = ki299_load_doc_(ctx, k_src, NULL, "b4_d2");
    LNV_REQUIRE(d1 != NULL && d2 != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, d1, &idesc, &inst) == LNV_OK);
    LNV_CHECK_OK(lnv_layout_apply_patch(inst, d2, NULL));
    root = lnv_layout_instance_root(inst);
    footer = lnv_ui_find(ui, (LnvNode){0}, "root/footer");
    LNV_REQUIRE(!lnv_node_is_null(footer));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 4u);
    {
        LnvNode c = lnv_node_first_child(ui, root);
        int idx = 0;
        while (!lnv_node_is_null(c)) {
            LNV_REQUIRE(idx < 4);
            LNV_CHECK_OK(lnv_node_get(ui, c, LNV_PROP_TEXT, &v));
            LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == strlen(k_exp1[idx]) &&
                      memcmp(v.u.str.ptr, k_exp1[idx], v.u.str.len) == 0);
            if (idx == 3) LNV_CHECK(c.id == footer.id);
            c = lnv_node_next_sibling(ui, c);
            idx++;
        }
        LNV_CHECK_EQ_INT(idx, 4);
    }
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(d2);
    lnv_layout_doc_release(d1);

    /* Multi-UI-node logical child reorder: nested Repeat emits 2 UI sibling Texts per outer key. */
    v = mk_i32_(3); LNV_CHECK_OK(lnv_store_set(st, "groups.count", &v));
    v = mk_str_("a"); LNV_CHECK_OK(lnv_store_set(st, "groups[0].id", &v));
    v = mk_i32_(2); LNV_CHECK_OK(lnv_store_set(st, "groups[0].subs.count", &v));
    v = mk_str_("a0"); LNV_CHECK_OK(lnv_store_set(st, "groups[0].subs[0].sid", &v));
    v = mk_str_("A0"); LNV_CHECK_OK(lnv_store_set(st, "groups[0].subs[0].label", &v));
    v = mk_str_("a1"); LNV_CHECK_OK(lnv_store_set(st, "groups[0].subs[1].sid", &v));
    v = mk_str_("A1"); LNV_CHECK_OK(lnv_store_set(st, "groups[0].subs[1].label", &v));
    v = mk_str_("b"); LNV_CHECK_OK(lnv_store_set(st, "groups[1].id", &v));
    v = mk_i32_(2); LNV_CHECK_OK(lnv_store_set(st, "groups[1].subs.count", &v));
    v = mk_str_("b0"); LNV_CHECK_OK(lnv_store_set(st, "groups[1].subs[0].sid", &v));
    v = mk_str_("B0"); LNV_CHECK_OK(lnv_store_set(st, "groups[1].subs[0].label", &v));
    v = mk_str_("b1"); LNV_CHECK_OK(lnv_store_set(st, "groups[1].subs[1].sid", &v));
    v = mk_str_("B1"); LNV_CHECK_OK(lnv_store_set(st, "groups[1].subs[1].label", &v));
    v = mk_str_("c"); LNV_CHECK_OK(lnv_store_set(st, "groups[2].id", &v));
    v = mk_i32_(2); LNV_CHECK_OK(lnv_store_set(st, "groups[2].subs.count", &v));
    v = mk_str_("c0"); LNV_CHECK_OK(lnv_store_set(st, "groups[2].subs[0].sid", &v));
    v = mk_str_("C0"); LNV_CHECK_OK(lnv_store_set(st, "groups[2].subs[0].label", &v));
    v = mk_str_("c1"); LNV_CHECK_OK(lnv_store_set(st, "groups[2].subs[1].sid", &v));
    v = mk_str_("C1"); LNV_CHECK_OK(lnv_store_set(st, "groups[2].subs[1].label", &v));

    d1 = ki299_load_doc_(ctx, k_nested, NULL, "b4_d_n1");
    d2 = ki299_load_doc_(ctx, k_nested, NULL, "b4_d_n2");
    LNV_REQUIRE(d1 != NULL && d2 != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, d1, &idesc, &inst) == LNV_OK);
    /* Reorder outer keys [a, b, c] -> [c, a, b], then self-patch. */
    v = mk_str_("c"); LNV_CHECK_OK(lnv_store_set(st, "groups[0].id", &v));
    v = mk_str_("c0"); LNV_CHECK_OK(lnv_store_set(st, "groups[0].subs[0].sid", &v));
    v = mk_str_("C0"); LNV_CHECK_OK(lnv_store_set(st, "groups[0].subs[0].label", &v));
    v = mk_str_("c1"); LNV_CHECK_OK(lnv_store_set(st, "groups[0].subs[1].sid", &v));
    v = mk_str_("C1"); LNV_CHECK_OK(lnv_store_set(st, "groups[0].subs[1].label", &v));
    v = mk_str_("a"); LNV_CHECK_OK(lnv_store_set(st, "groups[1].id", &v));
    v = mk_str_("a0"); LNV_CHECK_OK(lnv_store_set(st, "groups[1].subs[0].sid", &v));
    v = mk_str_("A0"); LNV_CHECK_OK(lnv_store_set(st, "groups[1].subs[0].label", &v));
    v = mk_str_("a1"); LNV_CHECK_OK(lnv_store_set(st, "groups[1].subs[1].sid", &v));
    v = mk_str_("A1"); LNV_CHECK_OK(lnv_store_set(st, "groups[1].subs[1].label", &v));
    v = mk_str_("b"); LNV_CHECK_OK(lnv_store_set(st, "groups[2].id", &v));
    v = mk_str_("b0"); LNV_CHECK_OK(lnv_store_set(st, "groups[2].subs[0].sid", &v));
    v = mk_str_("B0"); LNV_CHECK_OK(lnv_store_set(st, "groups[2].subs[0].label", &v));
    v = mk_str_("b1"); LNV_CHECK_OK(lnv_store_set(st, "groups[2].subs[1].sid", &v));
    v = mk_str_("B1"); LNV_CHECK_OK(lnv_store_set(st, "groups[2].subs[1].label", &v));
    LNV_CHECK_OK(lnv_layout_apply_patch(inst, d2, NULL));
    root = lnv_layout_instance_root(inst);
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 7u);
    {
        LnvNode c = lnv_node_first_child(ui, root);
        int idx = 0;
        while (!lnv_node_is_null(c)) {
            LNV_REQUIRE(idx < 7);
            LNV_CHECK_OK(lnv_node_get(ui, c, LNV_PROP_TEXT, &v));
            LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == strlen(k_exp2[idx]) &&
                      memcmp(v.u.str.ptr, k_exp2[idx], v.u.str.len) == 0);
            c = lnv_node_next_sibling(ui, c);
            idx++;
        }
        LNV_CHECK_EQ_INT(idx, 7);
    }

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(d2);
    lnv_layout_doc_release(d1);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_e_single_child_hot_reload(void)
{
    static const char k_old[] =
        "--! lnvl 1\n"
        "{ ScrollView; id = \"sv\"; { Text; id = \"old\"; text = \"Old\"; } }\n";
    static const char k_new[] =
        "--! lnvl 1\n"
        "{ ScrollView; id = \"sv\"; { Column; id = \"col\"; { Text; text = \"New\"; } } }\n";
    static const char k_col_old[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\";\n"
        "  { Text; id = \"x\"; text = \"X\"; };\n"
        "  { Text; id = \"w\"; when = bind \"show_w\"; text = \"W\"; };\n"
        "  { Text; id = \"y\"; text = \"Y\"; };\n"
        "}\n";
    static const char k_col_bad_src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\";\n"
        "  { Text; id = \"y\"; text = \"Y\"; };\n"
        "  { Column; id = \"z\"; { Text; text = \"Z\"; }; };\n"
        "}\n";
    static const char k_col_bad_replace_src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\";\n"
        "  { Text; id = \"w\"; when = bind \"show_w\"; text = \"W2\"; };\n"
        "  { Column; id = \"z\"; { Text; text = \"Z\"; }; };\n"
        "}\n";
    const LnvAllocator *al = lnv_default_allocator();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *d1 = NULL, *d2 = NULL, *dc1 = NULL, *dc_bad = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *diags = NULL;
    LnvLayoutDiagList *ldiags = NULL;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    uint32_t i, text_sym = UINT32_MAX;
    LnvValue v;
    LnvNode root, ch;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    d1 = ki299_load_doc_(ctx, k_old, NULL, "b4_e1");
    d2 = ki299_load_doc_(ctx, k_new, NULL, "b4_e2");
    LNV_REQUIRE(d1 != NULL && d2 != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, d1, NULL, &inst) == LNV_OK);
    LNV_CHECK_OK(lnv_layout_apply_patch(inst, d2, NULL));
    LNV_CHECK(!lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "sv/col")));
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "sv/old")));
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(d2);
    lnv_layout_doc_release(d1);

    /* Non-single-child container Column{X, when(W), Y} -> Column{Y, Text{Text}}:
     * z fails with LNV_ERR_INVALID_ARGUMENT and MUST NOT reorder UI vs instance children. */
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_bool_(false); LNV_CHECK_OK(lnv_store_set(st, "show_w", &v));
    idesc.model = lnv_store_model(st);
    dc1 = ki299_load_doc_(ctx, k_col_old, NULL, "b4_e_c1");
    LNV_REQUIRE(dc1 != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, dc1, &idesc, &inst) == LNV_OK);

    LNV_REQUIRE(lnvl_parse(al, k_col_bad_src, strlen(k_col_bad_src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    for (i = 0u; i < sdoc->sym_count; ++i) {
        if (strcmp(sdoc->strings[sdoc->syms[i].name_str], "Text") == 0) { text_sym = i; break; }
    }
    LNV_REQUIRE(text_sym != UINT32_MAX);
    for (i = 0u; i < sdoc->node_count; ++i) {
        if (sdoc->nodes[i].id_str != 0u && strcmp(sdoc->strings[sdoc->nodes[i].id_str], "z") == 0) {
            sdoc->nodes[i].sym_widget = text_sym; /* Text cannot accept a child -> LNV_ERR_INVALID_ARGUMENT */
            break;
        }
    }
    LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
    lnvl_sema_doc_destroy(sdoc);
    LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &dc_bad, &ldiags) == LNV_OK);
    lnv_layout_diag_list_destroy(ldiags);
    lnv_free(al, bin, bin_len, 1u);

    LNV_CHECK_EQ_INT(lnv_layout_apply_patch(inst, dc_bad, NULL), LNV_ERR_INVALID_ARGUMENT);
    /* Activating when(W) proves instance order is still [X, when(W), Y], matching UI order [X, W, Y]. */
    v = mk_bool_(true); LNV_CHECK_OK(lnv_store_set(st, "show_w", &v));
    root = lnv_layout_instance_root(inst);
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 3u);
    {
        static const char *const k_exp[3] = { "X", "W", "Y" };
        int idx = 0;
        ch = lnv_node_first_child(ui, root);
        while (!lnv_node_is_null(ch)) {
            LNV_REQUIRE(idx < 3);
            LNV_CHECK_OK(lnv_node_get(ui, ch, LNV_PROP_TEXT, &v));
            LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 1u && v.u.str.ptr[0] == k_exp[idx][0]);
            ch = lnv_node_next_sibling(ui, ch);
            idx++;
        }
        LNV_CHECK_EQ_INT(idx, 3);
    }

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(dc_bad);
    lnv_layout_doc_release(dc1);

    /* Matched `when` child replaced (old InstNode freed) before a later sibling fails:
     * old_order MUST track the replacement node instead of dereferencing the freed node (UAF). */
    v = mk_bool_(true); LNV_CHECK_OK(lnv_store_set(st, "show_w", &v));
    dc1 = ki299_load_doc_(ctx, k_col_old, NULL, "b4_e_r1");
    LNV_REQUIRE(dc1 != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, dc1, &idesc, &inst) == LNV_OK);
    LNV_REQUIRE(lnvl_parse(al, k_col_bad_replace_src, strlen(k_col_bad_replace_src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    text_sym = UINT32_MAX;
    for (i = 0u; i < sdoc->sym_count; ++i) {
        if (strcmp(sdoc->strings[sdoc->syms[i].name_str], "Text") == 0) { text_sym = i; break; }
    }
    LNV_REQUIRE(text_sym != UINT32_MAX);
    for (i = 0u; i < sdoc->node_count; ++i) {
        if (sdoc->nodes[i].id_str != 0u && strcmp(sdoc->strings[sdoc->nodes[i].id_str], "z") == 0) {
            sdoc->nodes[i].sym_widget = text_sym;
            break;
        }
    }
    bin = NULL; bin_len = 0u;
    LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
    lnvl_sema_doc_destroy(sdoc);
    LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &dc_bad, &ldiags) == LNV_OK);
    lnv_layout_diag_list_destroy(ldiags);
    lnv_free(al, bin, bin_len, 1u);

    LNV_CHECK_EQ_INT(lnv_layout_apply_patch(inst, dc_bad, NULL), LNV_ERR_INVALID_ARGUMENT);
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(dc_bad);
    lnv_layout_doc_release(dc1);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_f_slot_scope_when_repeat_params(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "    { Component;\n"
        "        name = \"Inner\";\n"
        "        params = { title = { type = \"String\", default = \"WRONG\" } };\n"
        "        { Column; { Slot; }; };\n"
        "    };\n"
        "    { Component;\n"
        "        name = \"Gate\";\n"
        "        { Column; { Column; id = \"g\"; when = bind \"open\"; { Slot; }; }; };\n"
        "    };\n"
        "    { Component;\n"
        "        name = \"RepBox\";\n"
        "        { Column; { Repeat; items = bind \"items\"; { Column; { Slot; }; }; }; };\n"
        "    };\n"
        "    { Component;\n"
        "        name = \"Outer\";\n"
        "        params = { title = { type = \"String\", default = \"Hello\" } };\n"
        "        { Inner; title = \"WRONG\"; { Text; id = \"pt\"; text = bind \"param.title\"; }; };\n"
        "    };\n"
        "}\n";
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  uses = { \"res://slot_scope.lnvl\" };\n"
        "  { Gate; { Text; id = \"gt\"; text = \"GatedSlot\"; }; };\n"
        "  { RepBox; { Text; id = \"rt\"; text = \"RepSlot\"; }; };\n"
        "  { Outer; title = \"Hello\"; };\n"
        "}\n";
    MemFsFile_ files[1];
    MemFsCtx_ mctx;
    LnvFileSystem mfs;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvNode pt, gt;
    LnvValue v;

    files[0].path = "slot_scope.lnvl";
    files[0].data = k_lib;
    files[0].len = strlen(k_lib);
    mctx.files = files;
    mctx.count = 1u;
    mfs = lnv_file_system_init();
    mfs.open_read = memfs_open_;
    mfs.read = memfs_read_;
    mfs.file_size = memfs_size_;
    mfs.close = memfs_close_;
    mfs.user = &mctx;
    ld.fs = &mfs;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_bool_(false); LNV_CHECK_OK(lnv_store_set(st, "open", &v));
    v = mk_i32_(2); LNV_CHECK_OK(lnv_store_set(st, "items.count", &v));
    idesc.model = lnv_store_model(st);

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), &ld, &doc, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    LNV_CHECK(!lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/rt")));
    pt = lnv_ui_find(ui, (LnvNode){0}, "root/pt");
    LNV_REQUIRE(!lnv_node_is_null(pt));
    LNV_CHECK_OK(lnv_node_get(ui, pt, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 5u && memcmp(v.u.str.ptr, "Hello", 5u) == 0);

    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, (LnvNode){0}, "root/g/gt")));
    v = mk_bool_(true); LNV_CHECK_OK(lnv_store_set(st, "open", &v));
    gt = lnv_ui_find(ui, (LnvNode){0}, "root/g/gt");
    LNV_CHECK(!lnv_node_is_null(gt));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

typedef struct Ki1065DiagRec_ {
    uint32_t  count;
    LnvPropId last_prop;
    LnvResult last_err;
} Ki1065DiagRec_;

static void ki1065_diag_cb_(void *user, LnvNode node, LnvPropId prop, LnvResult err, const char *msg)
{
    Ki1065DiagRec_ *rec = (Ki1065DiagRec_ *)user;
    LNV_UNUSED(node); LNV_UNUSED(msg);
    rec->count++;
    rec->last_prop = prop;
    rec->last_err = err;
}

static void test_b4_g_patch_invalid_prop_atomic(void)
{
    static const char k_old[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\"; { Text; id = \"t\"; class = \"oldcls\"; text = bind \"msg\"; opacity = 0.5; width = 100; } }\n";
    static const char k_new[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\"; { Text; id = \"t\"; text = bind \"msg\"; opacity = 0.9; width = 220; } }\n";
    static const char k_btn_old[] =
        "--! lnvl 1\n"
        "{ Column; id = \"broot\"; { Button; id = \"b\"; class = \"oldcls\"; text = \"Go\"; opacity = 0.5; width = 100; } }\n";
    static const char k_fail_ev[] =
        "--! lnvl 1\n"
        "{ Column; id = \"broot\"; { Button; id = \"b_new\"; class = \"newcls\"; style = style { background = \"#ff0000\"; }; text = \"Changed\"; opacity = 0.1; width = 300; onClick = \"go\"; } }\n";
    const LnvAllocator *al = lnv_default_allocator();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *d_old = NULL, *d_bad = NULL, *d_badev = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    Ki1065DiagRec_ diag = { 0u, 0u, LNV_OK };
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *diags = NULL;
    LnvLayoutDiagList *ldiags = NULL;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    uint32_t i, bad_str = 0u;
    LnvNode t;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_str_("before"); LNV_CHECK_OK(lnv_store_set(st, "msg", &v));
    idesc.model = lnv_store_model(st);
    idesc.on_eval_error = ki1065_diag_cb_;
    idesc.user = &diag;

    d_old = ki299_load_doc_(ctx, k_old, NULL, "b4_g_old");
    LNV_REQUIRE(d_old != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, d_old, &idesc, &inst) == LNV_OK);

    /* (a) Unknown property emits 1 diagnostic and is skipped; rest applies cleanly (RFC-0015 §4.3). */
    LNV_REQUIRE(lnvl_parse(al, k_new, strlen(k_new), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    LNV_REQUIRE(lnvl_sema_doc_intern_str_(sdoc, "noSuchProp", 10u, &bad_str));
    for (i = 0u; i < sdoc->prop_assign_count; ++i) {
        uint32_t sym = sdoc->prop_assigns[i].sym_prop;
        if (strcmp(sdoc->strings[sdoc->syms[sym].name_str], "opacity") == 0) {
            sdoc->syms[sym].name_str = bad_str;
            break;
        }
    }
    LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
    lnvl_sema_doc_destroy(sdoc);
    LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &d_bad, &ldiags) == LNV_OK);
    lnv_layout_diag_list_destroy(ldiags);
    lnv_free(al, bin, bin_len, 1u);

    LNV_CHECK_EQ_INT(lnv_layout_apply_patch(inst, d_bad, NULL), LNV_OK);
    LNV_CHECK_EQ_U64(diag.count, 1u);
    LNV_CHECK_EQ_INT(diag.last_err, LNV_ERR_NOT_FOUND);
    v = mk_str_("after"); LNV_CHECK_OK(lnv_store_set(st, "msg", &v));
    step_ui_(ui, 400.0f, 300.0f, 16000000);
    t = lnv_ui_find(ui, (LnvNode){0}, "root/t");
    LNV_REQUIRE(!lnv_node_is_null(t));
    LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 5u && memcmp(v.u.str.ptr, "after", 5u) == 0);
    LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_WIDTH, &v));
    LNV_CHECK(v.type == LNV_VALUE_LENGTH);
    LNV_CHECK_NEAR(v.u.length.value, 220.0f, 0.5f);

    /* (b) Failing patch changing id/class/style+event MUST keep OLD id, class, theme, and props intact. */
    {
        LnvLayoutDoc *d_bold = ki299_load_doc_(ctx, k_btn_old, NULL, "b4_g_btn_old");
        LnvLayoutInstance *binst = NULL;
        LnvNode b;
        LNV_REQUIRE(d_bold != NULL);
        LNV_REQUIRE(lnv_layout_instantiate(ui, d_bold, &idesc, &binst) == LNV_OK);
        b = lnv_ui_find(ui, lnv_layout_instance_root(binst), "b");
        LNV_REQUIRE(!lnv_node_is_null(b));
        LNV_REQUIRE(lnvl_parse(al, k_fail_ev, strlen(k_fail_ev), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
        LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
        lnvl_sema_diag_list_destroy(diags);
        lnvl_cst_destroy(cst);
        LNV_REQUIRE(lnvl_sema_doc_intern_str_(sdoc, "onNoSuchEvent", 13u, &bad_str));
        for (i = 0u; i < sdoc->event_assign_count; ++i) {
            uint32_t sym = sdoc->event_assigns[i].sym_event;
            if (strcmp(sdoc->strings[sdoc->syms[sym].name_str], "onClick") == 0) {
                sdoc->syms[sym].name_str = bad_str;
                break;
            }
        }
        LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
        lnvl_sema_doc_destroy(sdoc);
        LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &d_badev, &ldiags) == LNV_OK);
        lnv_layout_diag_list_destroy(ldiags);
        lnv_free(al, bin, bin_len, 1u);

        LNV_CHECK(lnv_layout_apply_patch(binst, d_badev, NULL) != LNV_OK);
        LNV_CHECK(strcmp(lnv_node_name(ui, b), "b") == 0);
        LNV_CHECK(lnv_node_has_class(ui, b, "oldcls"));
        LNV_CHECK(!lnv_node_has_class(ui, b, "newcls"));
        LNV_CHECK_OK(lnv_node_get(ui, b, LNV_PROP_OPACITY, &v));
        LNV_CHECK_NEAR(v.u.f, 0.5f, 0.01f);
        LNV_CHECK_OK(lnv_node_get(ui, b, LNV_PROP_WIDTH, &v));
        LNV_CHECK_NEAR(v.u.length.value, 100.0f, 0.5f);
        lnv_layout_instance_destroy(binst);
        lnv_layout_doc_release(d_bold);
    }

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(d_badev);
    lnv_layout_doc_release(d_bad);
    lnv_layout_doc_release(d_old);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_ki1065_unknown_enum_and_type_mismatch_skipped(void)
{
    static const char k_old[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\"; { Text; id = \"t\"; text = \"v1\"; textAlign = \"center\"; maxLines = 2; width = 100; } }\n";
    static const char k_new[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\"; { Text; id = \"t\"; text = \"v2\"; textAlign = \"center\"; maxLines = 5; width = 180; } }\n";
    const LnvAllocator *al = lnv_default_allocator();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    static const char k_none[] = "--! lnvl 1\n{ Column; id = \"root\"; { Text; id = \"t\"; text = \"v3\"; } }\n";
    LnvLayoutDoc *d_old = NULL, *d_bad = NULL, *d_none = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    Ki1065DiagRec_ diag = { 0u, 0u, LNV_OK };
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *diags = NULL;
    LnvLayoutDiagList *ldiags = NULL;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    uint32_t i, str_bad_type = 0u;
    LnvNode t;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    idesc.on_eval_error = ki1065_diag_cb_;
    idesc.user = &diag;

    d_old = ki299_load_doc_(ctx, k_old, NULL, "ki1065_old");
    LNV_REQUIRE(d_old != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, d_old, &idesc, &inst) == LNV_OK);

    LNV_REQUIRE(lnvl_parse(al, k_new, strlen(k_new), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    for (i = 0u; i < sdoc->string_count; ++i) {
        if (strcmp(sdoc->strings[i], "center") == 0) {
            memcpy(sdoc->strings[i], "bogusx", 6u);
            break;
        }
    }
    LNV_REQUIRE(lnvl_sema_doc_intern_str_(sdoc, "oops", 4u, &str_bad_type));
    for (i = 0u; i < sdoc->val_count; ++i) {
        if (sdoc->vals[i].kind == LNVL_VALP_INT32 && sdoc->vals[i].u.i32 == 5) {
            sdoc->vals[i].kind = LNVL_VALP_STRING;
            sdoc->vals[i].u.str_idx = str_bad_type;
            break;
        }
    }
    LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
    lnvl_sema_doc_destroy(sdoc);
    LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &d_bad, &ldiags) == LNV_OK);
    lnv_layout_diag_list_destroy(ldiags);
    lnv_free(al, bin, bin_len, 1u);

    LNV_CHECK_EQ_INT(lnv_layout_apply_patch(inst, d_bad, NULL), LNV_OK);
    LNV_CHECK_EQ_U64(diag.count, 2u);

    t = lnv_ui_find(ui, (LnvNode){0}, "root/t");
    LNV_REQUIRE(!lnv_node_is_null(t));
    LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 2u && memcmp(v.u.str.ptr, "v2", 2u) == 0);
    LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_WIDTH, &v));
    LNV_CHECK_NEAR(v.u.length.value, 180.0f, 0.5f);
    LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_MAX_LINES, &v));
    LNV_CHECK_EQ_INT(v.u.i, 2);

    /* What was skipped is not forgotten (KI-1314): a later document without the properties clears them. */
    LNV_CHECK_EQ_INT(lnv_layout_apply_patch(inst, d_bad, NULL), LNV_OK);
    LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_MAX_LINES, &v));
    LNV_CHECK_EQ_INT(v.u.i, 2);
    LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_TEXT_ALIGN, &v));
    LNV_CHECK_EQ_U64(v.u.bits, (uint64_t)LNV_TEXT_ALIGN_CENTER);
    d_none = ki299_load_doc_(ctx, k_none, NULL, "ki1065_none");
    LNV_REQUIRE(d_none != NULL);
    LNV_CHECK_OK(lnv_layout_apply_patch(inst, d_none, NULL));
    LNV_CHECK_EQ_U64(lnv_ui_find(ui, (LnvNode){0}, "root/t").id, t.id);
    LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_MAX_LINES, &v));
    LNV_CHECK_EQ_INT(v.u.i, 0);
    LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_TEXT_ALIGN, &v));
    LNV_CHECK_EQ_U64(v.u.bits, (uint64_t)LNV_TEXT_ALIGN_START);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(d_none);
    lnv_layout_doc_release(d_bad);
    lnv_layout_doc_release(d_old);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

typedef struct Ki1065SubWatch_ {
    LnvModel       model;
    LnvModelVtbl   vtbl;
    LnvModel      *inner;
    uint32_t       sub_calls;
} Ki1065SubWatch_;

static LnvResult ki1065_sw_get_(LnvModel *m, const char *path, LnvValue *out)
{
    Ki1065SubWatch_ *sw = (Ki1065SubWatch_ *)m;
    return sw->inner->vtbl->get(sw->inner, path, out);
}

static LnvResult ki1065_sw_set_(LnvModel *m, const char *path, const LnvValue *val)
{
    Ki1065SubWatch_ *sw = (Ki1065SubWatch_ *)m;
    return sw->inner->vtbl->set(sw->inner, path, val);
}

static LnvResult ki1065_sw_sub_(LnvModel *m, const char *path, LnvModelChangedFn cb, void *user, uint64_t *tok)
{
    Ki1065SubWatch_ *sw = (Ki1065SubWatch_ *)m;
    LnvResult r = sw->inner->vtbl->subscribe(sw->inner, path, cb, user, tok);
    if (r == LNV_OK) sw->sub_calls++;
    return r;
}

static void ki1065_sw_unsub_(LnvModel *m, uint64_t tok)
{
    Ki1065SubWatch_ *sw = (Ki1065SubWatch_ *)m;
    sw->inner->vtbl->unsubscribe(sw->inner, tok);
}

static void test_ki1065_rollback_to_old_doc_oom_converges(void)
{
    static const char k_old[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Text; id = \"t\"; text = bind \"msg\"; }\n"
        "}\n";
    static const char k_new[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Text; id = \"t\"; toolTip = bind \"tip\"; text = bind \"msg2\"; }\n"
        "}\n";
    B4TrackAlloc_ ta;
    LnvAllocator al;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *d_old = NULL, *d_new = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvValue v;
    int64_t f;
    uint32_t oom_hits = 0u;

    b4_alloc_init_(&ta, &al);
    cd.allocator = &al;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_str_("oldmsg"); LNV_CHECK_OK(lnv_store_set(st, "msg", &v));
    v = mk_str_("newmsg"); LNV_CHECK_OK(lnv_store_set(st, "msg2", &v));
    v = mk_str_("newtip"); LNV_CHECK_OK(lnv_store_set(st, "tip", &v));
    idesc.model = lnv_store_model(st);

    d_old = ki299_load_doc_(ctx, k_old, NULL, "ki1065_rb_old");
    d_new = ki299_load_doc_(ctx, k_new, NULL, "ki1065_rb_new");
    LNV_REQUIRE(d_old != NULL && d_new != NULL);

    for (f = 1; f < 160; ++f) {
        LnvLayoutInstance *inst = NULL;
        LnvNode t;
        LnvResult pr;
        bool has_tip = false;

        LNV_REQUIRE(lnv_layout_instantiate(ui, d_old, &idesc, &inst) == LNV_OK);
        step_ui_(ui, 400.0f, 300.0f, (int64_t)(f * 64 + 16) * LNV_NS_PER_MS);
        ta.failed_once = false;
        ta.fail_after = f;
        pr = lnv_layout_apply_patch(inst, d_new, NULL);
        ta.fail_after = -1;

        if (ta.failed_once) {
            oom_hits++;
            LNV_CHECK_EQ_INT(pr, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK_OK(lnv_layout_apply_patch(inst, d_old, NULL));
            step_ui_(ui, 400.0f, 300.0f, (int64_t)(f * 64 + 32) * LNV_NS_PER_MS);
            t = lnv_ui_find(ui, (LnvNode){0}, "root/t");
            LNV_REQUIRE(!lnv_node_is_null(t));
            LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_TEXT, &v));
            LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 6u &&
                      memcmp(v.u.str.ptr, "oldmsg", 6u) == 0);
            has_tip = (lnv_node_get(ui, t, LNV_PROP_TOOL_TIP, &v) == LNV_OK &&
                       v.type == LNV_VALUE_STRING && v.u.str.len > 0u);
            LNV_CHECK(!has_tip);
        } else {
            LNV_CHECK_EQ_INT(pr, LNV_OK);
        }
        lnv_layout_instance_destroy(inst);
        if (!ta.failed_once && f > 60) break;
    }
    LNV_CHECK(oom_hits >= 8u);
    LNV_CHECK_EQ_U64(ta.size_mismatches, 0u);

    lnv_layout_doc_release(d_new);
    lnv_layout_doc_release(d_old);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static LnvLayoutDoc *ki1065_build_inapp_bind_doc_(LnvContext *ctx, const LnvAllocator *al,
                                                  const char *src, const char *bad_prop,
                                                  const char *real_prop, bool force_onetime)
{
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *diags = NULL;
    LnvLayoutDiagList *ldiags = NULL;
    LnvLayoutDoc *doc = NULL;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    uint32_t i, sym_bad = UINT32_MAX, sym_real = UINT32_MAX;

    if (lnvl_parse(al, src, strlen(src), LNVL_PARSE_DEFAULT, &cst) != LNV_OK) { lnv_test_fail(__FILE__, __LINE__, "parse"); return NULL; }
    if (lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) != LNV_OK) {
        lnvl_sema_diag_list_destroy(diags);
        lnvl_cst_destroy(cst);
        lnv_test_fail(__FILE__, __LINE__, "sema");
        return NULL;
    }
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    for (i = 0u; i < sdoc->sym_count; ++i) {
        const char *sn = sdoc->strings[sdoc->syms[i].name_str];
        if (strcmp(sn, bad_prop) == 0) sym_bad = i;
        if (strcmp(sn, real_prop) == 0) sym_real = i;
    }
    if (sym_bad == UINT32_MAX || sym_real == UINT32_MAX) { lnv_test_fail(__FILE__, __LINE__, "syms"); return NULL; }
    for (i = 0u; i < sdoc->prop_assign_count; ++i) {
        if (sdoc->prop_assigns[i].sym_prop == sym_bad) {
            sdoc->prop_assigns[i].sym_prop = sym_real;
            if (force_onetime && sdoc->prop_assigns[i].is_bind) {
                sdoc->bcods[sdoc->prop_assigns[i].val_or_bcod].mode = LNVL_BIND_MODE_ONETIME;
            }
        }
    }
    if (lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) != LNV_OK) { lnv_test_fail(__FILE__, __LINE__, "encode"); return NULL; }
    lnvl_sema_doc_destroy(sdoc);
    if (lnv_layout_load_binary(ctx, bin, bin_len, NULL, &doc, &ldiags) != LNV_OK) { lnv_test_fail(__FILE__, __LINE__, "load"); return NULL; }
    lnv_layout_diag_list_destroy(ldiags);
    lnv_free(al, bin, bin_len, 1u);
    return doc;
}

static void test_ki1065_inapplicable_bind_skipped(void)
{
    static const char k_old[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\"; { Text; id = \"t\"; text = bind \"msg\"; } }\n";
    static const char k_oneway[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Text; id = \"t\"; toolTip = bind \"tip\"; text = bind \"msg\"; };\n"
        "  { TextField; id = \"dummy\"; placeholder = \"keep_sym\"; };\n"
        "}\n";
    static const char k_twoway[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Text; id = \"t\"; toolTip = bind { \"tip\", mode = \"twoway\" }; text = bind \"msg\"; };\n"
        "  { TextField; id = \"dummy\"; placeholder = \"keep_sym\"; };\n"
        "}\n";
    const LnvAllocator *al = lnv_default_allocator();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *d_old = NULL, *d_ow = NULL, *d_tw = NULL, *d_ot = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    Ki1065DiagRec_ ds;
    LnvValue v;
    LnvNode t;

    memset(&ds, 0, sizeof(ds));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_str_("hello"); LNV_CHECK_OK(lnv_store_set(st, "msg", &v));
    v = mk_str_("ignored"); LNV_CHECK_OK(lnv_store_set(st, "tip", &v));
    idesc.model = lnv_store_model(st);
    idesc.on_eval_error = ki1065_diag_cb_;
    idesc.user = &ds;

    d_old = ki299_load_doc_(ctx, k_old, NULL, "ki1065_inapp_old");
    d_ow = ki1065_build_inapp_bind_doc_(ctx, al, k_oneway, "toolTip", "placeholder", false);
    d_tw = ki1065_build_inapp_bind_doc_(ctx, al, k_twoway, "toolTip", "placeholder", false);
    d_ot = ki1065_build_inapp_bind_doc_(ctx, al, k_oneway, "toolTip", "placeholder", true);

    ds.count = 0u;
    LNV_REQUIRE(lnv_layout_instantiate(ui, d_ow, &idesc, &inst) == LNV_OK);
    LNV_CHECK(ds.count >= 1u);
    lnv_layout_instance_destroy(inst);
    ds.count = 0u;
    LNV_REQUIRE(lnv_layout_instantiate(ui, d_tw, &idesc, &inst) == LNV_OK);
    LNV_CHECK(ds.count >= 1u);
    lnv_layout_instance_destroy(inst);
    ds.count = 0u;
    LNV_REQUIRE(lnv_layout_instantiate(ui, d_ot, &idesc, &inst) == LNV_OK);
    LNV_CHECK(ds.count >= 1u);
    lnv_layout_instance_destroy(inst);

    LNV_REQUIRE(lnv_layout_instantiate(ui, d_old, &idesc, &inst) == LNV_OK);
    ds.count = 0u;
    LNV_CHECK_OK(lnv_layout_apply_patch(inst, d_ow, NULL));
    LNV_CHECK(ds.count >= 1u);
    ds.count = 0u;
    LNV_CHECK_OK(lnv_layout_apply_patch(inst, d_tw, NULL));
    LNV_CHECK(ds.count >= 1u);
    ds.count = 0u;
    LNV_CHECK_OK(lnv_layout_apply_patch(inst, d_ot, NULL));
    LNV_CHECK(ds.count >= 1u);
    v = mk_str_("updated"); LNV_CHECK_OK(lnv_store_set(st, "msg", &v));
    step_ui_(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);
    t = lnv_ui_find(ui, (LnvNode){0}, "root/t");
    LNV_REQUIRE(!lnv_node_is_null(t));
    LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 7u && memcmp(v.u.str.ptr, "updated", 7u) == 0);
    lnv_layout_instance_destroy(inst);

    /* Attached properties (e.g. SplitView.size/minSize) apply to any child node (RFC-0011 §4.2). */
    {
        static const char k_att[] =
            "--! lnvl 1\n"
            "{ SplitView; id = \"sv\";\n"
            "  { Column; id = \"left\"; [\"SplitView.size\"] = 180; [\"SplitView.minSize\"] = 100; };\n"
            "  { Column; id = \"right\"; [\"SplitView.size\"] = \"fill\"; };\n"
            "}\n";
        LnvLayoutDoc *d_att = ki299_load_doc_(ctx, k_att, NULL, "ki1065_attached");
        LnvPropId pid_sz = 0u;
        LNV_REQUIRE(d_att != NULL);
        LNV_REQUIRE(lnv_ui_find_property(ui, "SplitView.size", &pid_sz) == LNV_OK);
        ds.count = 0u;
        LNV_REQUIRE(lnv_layout_instantiate(ui, d_att, &idesc, &inst) == LNV_OK);
        LNV_CHECK_EQ_U64(ds.count, 0u);
        t = lnv_ui_find(ui, (LnvNode){0}, "sv/left");
        LNV_REQUIRE(!lnv_node_is_null(t));
        LNV_CHECK_OK(lnv_node_get(ui, t, pid_sz, &v));
        LNV_CHECK(v.type == LNV_VALUE_LENGTH && v.u.length.value == 180.0f);
        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(d_att);
    }

    lnv_layout_doc_release(d_ot);
    lnv_layout_doc_release(d_tw);
    lnv_layout_doc_release(d_ow);
    lnv_layout_doc_release(d_old);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_ki1065_patch_bind_prealloc_oom(void)
{
    static const char k_old[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\"; { Text; id = \"t\"; text = bind \"msg\"; opacity = 0.5; width = 100; } }\n";
    static const char k_new[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\"; { Text; id = \"t\"; text = bind \"msg2\"; opacity = 0.9; width = 240; toolTip = bind \"tip\"; } }\n";
    TestAllocCtx_ tac;
    LnvAllocator al;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    Ki1065SubWatch_ sw;
    LnvLayoutDoc *d_old = NULL, *d_new = NULL;
    uint32_t prealloc_oom_hits = 0u;
    uint32_t total_oom_hits = 0u;
    int64_t f;

    ta_init_(&tac, &al);
    cd.allocator = &al;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);

    memset(&sw, 0, sizeof(sw));
    sw.inner = lnv_store_model(st);
    sw.vtbl.size = (uint32_t)sizeof(sw.vtbl);
    sw.vtbl.get = ki1065_sw_get_;
    sw.vtbl.set = ki1065_sw_set_;
    sw.vtbl.subscribe = ki1065_sw_sub_;
    sw.vtbl.unsubscribe = ki1065_sw_unsub_;
    sw.model.vtbl = &sw.vtbl;

    d_old = ki299_load_doc_(ctx, k_old, NULL, "ki1065_oom_old");
    d_new = ki299_load_doc_(ctx, k_new, NULL, "ki1065_oom_new");
    LNV_REQUIRE(d_old != NULL && d_new != NULL);

    for (f = 0; f <= 30; ++f) {
        LnvLayoutInstance *inst = NULL;
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        LnvLayoutDoc *ephemeral = NULL;
        LnvNode t;
        LnvValue v;
        LnvResult pr;
        char buf[32];

        v = mk_str_("before"); LNV_CHECK_OK(lnv_store_set(st, "msg", &v));
        v = mk_str_("newmsg"); LNV_CHECK_OK(lnv_store_set(st, "msg2", &v));
        v = mk_str_("newtip"); LNV_CHECK_OK(lnv_store_set(st, "tip", &v));
        idesc.model = &sw.model;
        LNV_REQUIRE(lnv_layout_instantiate(ui, d_old, &idesc, &inst) == LNV_OK);
        step_ui_(ui, 400.0f, 300.0f, (int64_t)(f * 64 + 16) * LNV_NS_PER_MS);

        ephemeral = ki299_load_doc_(ctx, k_new, NULL, "ki1065_oom_ephem");
        LNV_REQUIRE(ephemeral != NULL);

        sw.sub_calls = 0u;
        tac.failed_once = false;
        tac.fail_after = f;
        pr = lnv_layout_apply_patch(inst, ephemeral, NULL);
        tac.fail_after = -1;
        lnv_layout_doc_release(ephemeral);

        if (tac.failed_once) {
            total_oom_hits++;
            LNV_CHECK_EQ_INT(pr, LNV_ERR_OUT_OF_MEMORY);
            t = lnv_ui_find(ui, (LnvNode){0}, "root/t");
            LNV_REQUIRE(!lnv_node_is_null(t));
            LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_OPACITY, &v));
            LNV_CHECK_NEAR(v.u.f, 0.5f, 0.01f);
            LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_WIDTH, &v));
            LNV_CHECK_NEAR(v.u.length.value, 100.0f, 0.5f);
            if (sw.sub_calls < 2u) {
                prealloc_oom_hits++;
                snprintf(buf, sizeof(buf), "live_%d", (int)f);
                v = mk_str_(buf); LNV_CHECK_OK(lnv_store_set(st, "msg", &v));
                step_ui_(ui, 400.0f, 300.0f, (int64_t)(f * 64 + 32) * LNV_NS_PER_MS);
                LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_TEXT, &v));
                LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == strlen(buf) &&
                          memcmp(v.u.str.ptr, buf, strlen(buf)) == 0);
            }
            LNV_CHECK_OK(lnv_layout_apply_patch(inst, d_new, NULL));
            step_ui_(ui, 400.0f, 300.0f, (int64_t)(f * 64 + 48) * LNV_NS_PER_MS);
            LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_OPACITY, &v));
            LNV_CHECK_NEAR(v.u.f, 0.9f, 0.01f);
            LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_WIDTH, &v));
            LNV_CHECK_NEAR(v.u.length.value, 240.0f, 0.5f);
            LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_TEXT, &v));
            LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 6u &&
                      memcmp(v.u.str.ptr, "newmsg", 6u) == 0);
            LNV_CHECK_OK(lnv_node_get(ui, t, LNV_PROP_TOOL_TIP, &v));
            LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 6u &&
                      memcmp(v.u.str.ptr, "newtip", 6u) == 0);
        } else {
            LNV_CHECK_EQ_INT(pr, LNV_OK);
        }
        lnv_layout_instance_destroy(inst);
    }
    LNV_CHECK(prealloc_oom_hits >= 10u);
    LNV_CHECK(total_oom_hits >= prealloc_oom_hits);

    lnv_layout_doc_release(d_new);
    lnv_layout_doc_release(d_old);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

typedef struct B4HSizeEntry_ {
    void  *ptr;
    size_t size;
} B4HSizeEntry_;

typedef struct B4HAlloc_ {
    const LnvAllocator *inner;
    B4HSizeEntry_       entries[4096];
    uint32_t            count;
    uint32_t            mismatches;
    uint32_t            leaks;
} B4HAlloc_;

static void *b4h_alloc_(void *user, size_t size, size_t align)
{
    B4HAlloc_ *a = (B4HAlloc_ *)user;
    void *p = a->inner->alloc(a->inner->user, size, align);
    if (p != NULL && a->count < 4096u) {
        a->entries[a->count].ptr = p;
        a->entries[a->count].size = size;
        a->count++;
    }
    return p;
}

static void *b4h_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    B4HAlloc_ *a = (B4HAlloc_ *)user;
    uint32_t i;
    void *np;
    if (ptr != NULL) {
        for (i = 0u; i < a->count; ++i) {
            if (a->entries[i].ptr == ptr) {
                if (a->entries[i].size != old_size) a->mismatches++;
                break;
            }
        }
    }
    if (new_size == 0u) {
        if (ptr != NULL) {
            a->inner->free(a->inner->user, ptr, old_size, align);
            for (i = 0u; i < a->count; ++i) {
                if (a->entries[i].ptr == ptr) { a->entries[i] = a->entries[--a->count]; break; }
            }
        }
        return NULL;
    }
    np = a->inner->realloc(a->inner->user, ptr, old_size, new_size, align);
    if (np != NULL) {
        if (ptr != NULL) {
            for (i = 0u; i < a->count; ++i) {
                if (a->entries[i].ptr == ptr) {
                    a->entries[i].ptr = np;
                    a->entries[i].size = new_size;
                    return np;
                }
            }
        }
        if (a->count < 4096u) {
            a->entries[a->count].ptr = np;
            a->entries[a->count].size = new_size;
            a->count++;
        }
    }
    return np;
}

static void b4h_free_(void *user, void *ptr, size_t size, size_t align)
{
    B4HAlloc_ *a = (B4HAlloc_ *)user;
    uint32_t i;
    if (ptr != NULL) {
        for (i = 0u; i < a->count; ++i) {
            if (a->entries[i].ptr == ptr) {
                if (a->entries[i].size != size) a->mismatches++;
                a->entries[i] = a->entries[--a->count];
                break;
            }
        }
    }
    a->inner->free(a->inner->user, ptr, size, align);
}

static void b4_err_cb_(void *user, LnvNode node, LnvPropId prop, LnvResult err, const char *msg);

static void test_b4_h_strt_embedded_nul(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; { Text; text = \"aXbbbb\"; } }\n";
    static const char *const k_nul_texts[3] = {
        "--! lnvl 1\n{ Column; { Text; text = \"a\\0bbbb\"; } }\n",
        "--! lnvl 1\n{ Column; { Text; text = \"a\\x00bbbb\"; } }\n",
        "--! lnvl 1\n{ Column; { Text; text = \"a\\u{0}bbbb\"; } }\n",
    };
    static const char k_tr_src[] =
        "--! lnvl 1\n{ Column; id = \"root\"; { Text; id = \"t\"; text = tr(\"nul_key\", bind \"x\"); } }\n";
    const LnvAllocator *al = lnv_default_allocator();
    B4HAlloc_ ba;
    LnvAllocator bal;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *diags = NULL;
    LnvLayoutDiagList *ldiags = NULL;
    LnvLayoutDoc *bdoc = NULL;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    uint32_t i;
    bool mutated = false;

    memset(&ba, 0, sizeof(ba));
    ba.inner = al;
    bal = lnv_allocator_init();
    bal.alloc = b4h_alloc_;
    bal.realloc = b4h_realloc_;
    bal.free = b4h_free_;
    bal.user = &ba;
    cd.allocator = &bal;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnvl_parse(al, k_src, strlen(k_src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    for (i = 0u; i < sdoc->string_count; ++i) {
        if (sdoc->string_lens[i] == 6u && memcmp(sdoc->strings[i], "aXbbbb", 6u) == 0) {
            sdoc->strings[i][1] = '\0';
            mutated = true;
            break;
        }
    }
    LNV_REQUIRE(mutated);
    LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
    lnvl_sema_doc_destroy(sdoc);

    LNV_CHECK_EQ_INT(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &bdoc, &ldiags), LNV_ERR_INVALID_DATA);
    LNV_CHECK(bdoc == NULL);
    if (bdoc != NULL) lnv_layout_doc_release(bdoc);
    lnv_layout_diag_list_destroy(ldiags);
    lnv_free(al, bin, bin_len, 1u);

    /* Text path escapes (\0, \x00, \u{0}) must also be rejected with zero alloc size mismatch. */
    for (i = 0u; i < 3u; ++i) {
        LnvLayoutDoc *tdoc = NULL;
        LnvLayoutDiagList *tdiags = NULL;
        LNV_CHECK_EQ_INT(lnv_layout_load_text(ctx, k_nul_texts[i], strlen(k_nul_texts[i]), NULL, &tdoc, &tdiags),
                         LNV_ERR_INVALID_DATA);
        LNV_CHECK(tdoc == NULL);
        if (tdoc != NULL) lnv_layout_doc_release(tdoc);
        lnv_layout_diag_list_destroy(tdiags);
    }

    /* Host resolve_tr returning embedded NUL must trigger eval error and keep previous text. */
    {
        LnvUi *ui = NULL;
        LnvStore *st = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        B4TrReentry_ tr;
        LnvResult eval_err = LNV_OK;
        LnvValue v;
        memset(&tr, 0, sizeof(tr));
        tr.emit_nul = true;
        hooks.resolve_tr = b4_resolve_tr_;
        hooks.user = &tr;
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        ki299_register_widgets_(ui);
        LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
        v = mk_str_("x0"); LNV_CHECK_OK(lnv_store_set(st, "x", &v));
        idesc.model = lnv_store_model(st);
        idesc.hooks = &hooks;
        idesc.on_eval_error = b4_err_cb_;
        idesc.user = &eval_err;
        doc = ki299_load_doc_(ctx, k_tr_src, NULL, "b4_h_tr");
        LNV_REQUIRE(doc != NULL);
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
        step_ui_(ui, 400.0f, 300.0f, 16000000);
        LNV_CHECK_EQ_INT(eval_err, LNV_ERR_INVALID_DATA);
        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc);
        lnv_store_destroy(st);
        lnv_ui_destroy(ui);
    }

    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(ba.mismatches, 0u);
    LNV_CHECK_EQ_U64(ba.count, 0u);
}

static void b4_err_cb_(void *user, LnvNode node, LnvPropId prop, LnvResult err, const char *msg)
{
    LnvResult *out = (LnvResult *)user;
    LNV_UNUSED(node); LNV_UNUSED(prop); LNV_UNUSED(msg);
    if (*out == LNV_OK) *out = err;
}

static void test_b4_i_vm_scratch_limit(void)
{
    /* Expression chaining 20 upper() calls on a 60 KiB string exceeds 1 MiB scratch if uncapped. */
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvResult eval_err = LNV_OK;
    static const char src[] =
        "--! lnvl 1\n{ Column; { Text; text = bind \""
        "upper(upper(upper(upper(upper(upper(upper(upper(upper(upper("
        "upper(upper(upper(upper(upper(upper(upper(upper(upper(upper("
        "s"
        "))))))))))))))))))))"
        "\"; }; }\n";
    char big[60001];
    LnvValue v;

    memset(big, 'a', 60000u);
    big[60000u] = '\0';

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_str_(big); LNV_CHECK_OK(lnv_store_set(st, "s", &v));
    idesc.model = lnv_store_model(st);
    idesc.on_eval_error = b4_err_cb_;
    idesc.user = &eval_err;

    doc = ki299_load_doc_(ctx, src, NULL, "b4_i");
    LNV_REQUIRE(doc != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 16000000);
    LNV_CHECK_EQ_INT(eval_err, LNV_ERR_LIMIT_EXCEEDED);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_k_partial_oom_exact_free(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Text; text = tr(\"fmt\", bind \"a\", bind \"b\"); };\n"
        "  { Repeat; items = bind \"items\"; { Text; text = bind \"item.name\"; }; };\n"
        "}\n";
    B4TrackAlloc_ ta;
    LnvAllocator al;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    int64_t f;
    LnvValue v;

    b4_alloc_init_(&ta, &al);
    cd.allocator = &al;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_str_("x"); LNV_CHECK_OK(lnv_store_set(st, "a", &v));
    v = mk_str_("y"); LNV_CHECK_OK(lnv_store_set(st, "b", &v));
    v = mk_i32_(1); LNV_CHECK_OK(lnv_store_set(st, "items.count", &v));
    v = mk_str_("n0"); LNV_CHECK_OK(lnv_store_set(st, "items[0].name", &v));
    doc = ki299_load_doc_(ctx, k_src, NULL, "b4_k");
    LNV_REQUIRE(doc != NULL);

    for (f = 0; f < 80; ++f) {
        LnvLayoutInstance *inst = NULL;
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        idesc.model = lnv_store_model(st);
        ta.fail_after = f;
        ta.failed_once = false;
        if (lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK) {
            ta.fail_after = -1;
            lnv_layout_instance_destroy(inst);
            if (!ta.failed_once) break;
        }
        ta.fail_after = -1;
    }
    LNV_CHECK_EQ_U64(ta.size_mismatches, 0u);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_l_repeat_sync_fail_keeps_reused(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Repeat; items = bind \"items\"; key = \"id\"; { Text; text = bind \"item.name\"; } }\n"
        "}\n";
    B4TrackAlloc_ ta;
    LnvAllocator al;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvNode root;
    LnvValue v;
    int64_t f;
    bool hit_fail = false;

    b4_alloc_init_(&ta, &al);
    cd.allocator = &al;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_i32_(2); LNV_CHECK_OK(lnv_store_set(st, "items.count", &v));
    v = mk_str_("k0"); LNV_CHECK_OK(lnv_store_set(st, "items[0].id", &v));
    v = mk_str_("A"); LNV_CHECK_OK(lnv_store_set(st, "items[0].name", &v));
    v = mk_str_("k1"); LNV_CHECK_OK(lnv_store_set(st, "items[1].id", &v));
    v = mk_str_("B"); LNV_CHECK_OK(lnv_store_set(st, "items[1].name", &v));
    v = mk_str_("k2"); LNV_CHECK_OK(lnv_store_set(st, "items[2].id", &v));
    v = mk_str_("C"); LNV_CHECK_OK(lnv_store_set(st, "items[2].name", &v));
    idesc.model = lnv_store_model(st);

    doc = ki299_load_doc_(ctx, k_src, NULL, "b4_l");
    LNV_REQUIRE(doc != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    root = lnv_layout_instance_root(inst);
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 2u);

    /* Fail midway through growing from 2 -> 3 items; reused items 0 and 1 must survive! */
    for (f = 1; f < 10; ++f) {
        v = mk_i32_(2); LNV_CHECK_OK(lnv_store_set(st, "items.count", &v));
        ta.fail_after = f;
        ta.failed_once = false;
        v = mk_i32_(3);
        (void)lnv_store_set(st, "items.count", &v);
        ta.fail_after = -1;
        if (ta.failed_once) {
            hit_fail = true;
            LNV_CHECK(lnv_node_child_count(ui, root) >= 2u);
            break;
        }
    }
    LNV_CHECK(hit_fail);
    lnv_layout_instance_destroy(inst);
    LNV_CHECK_EQ_U64(ta.size_mismatches, 0u);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_m_bind_slot_reuse(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Text; id = \"t\"; when = bind \"show\"; text = bind \"msg\"; }\n"
        "}\n";
    B4TrackAlloc_ ta;
    LnvAllocator al;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvValue v;
    int i;

    b4_alloc_init_(&ta, &al);
    cd.allocator = &al;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_bool_(false); LNV_CHECK_OK(lnv_store_set(st, "show", &v));
    v = mk_str_("hi"); LNV_CHECK_OK(lnv_store_set(st, "msg", &v));
    idesc.model = lnv_store_model(st);

    doc = ki299_load_doc_(ctx, k_src, NULL, "b4_m");
    LNV_REQUIRE(doc != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    ta.max_alloc_size = 0u;
    for (i = 0; i < 100; ++i) {
        v = mk_bool_(true);  LNV_CHECK_OK(lnv_store_set(st, "show", &v));
        v = mk_bool_(false); LNV_CHECK_OK(lnv_store_set(st, "show", &v));
    }
    {
        uint64_t max_100 = ta.max_alloc_size;
        for (i = 0; i < 1900; ++i) {
            v = mk_bool_(true);  LNV_CHECK_OK(lnv_store_set(st, "show", &v));
            v = mk_bool_(false); LNV_CHECK_OK(lnv_store_set(st, "show", &v));
        }
        /* With free-slot recycling, toggling 20x longer must not grow bind_slots or any buffer. */
        LNV_CHECK_EQ_U64(ta.max_alloc_size, max_100);
        LNV_CHECK_EQ_U64(ta.size_mismatches, 0u);
        LNV_CHECK(ta.max_alloc_size <= 8192u);
    }
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_s_destroy_reentrant_unsubscribe(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; { Text; text = bind \"msg\"; } }\n";
    static const LnvModelVtbl k_vtbl = {
        (uint32_t)sizeof(LnvModelVtbl), b4cm_get_, NULL, b4cm_sub_, b4cm_unsub_
    };
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    B4CountModel_ cm;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = mk_str_("hi"); LNV_CHECK_OK(lnv_store_set(st, "msg", &v));
    memset(&cm, 0, sizeof(cm));
    cm.base.vtbl = &k_vtbl;
    cm.inner = lnv_store_model(st);
    idesc.model = &cm.base;

    doc = ki299_load_doc_(ctx, k_src, NULL, "b4_s");
    LNV_REQUIRE(doc != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    cm.inst = inst;
    cm.destroy_on_unsub = true;
    lnv_layout_instance_destroy(inst);
    LNV_CHECK_EQ_U64(cm.sub_calls, cm.unsub_calls);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_j_comp_brush_params_isolated(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"DualBg\";\n"
        "    params = { bg1 = \"Brush\", bg2 = \"Brush\" };\n"
        "    { Column;\n"
        "      { Panel; id = \"p1\"; background = param \"bg1\"; };\n"
        "      { Panel; id = \"p2\"; background = param \"bg2\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://dualbg.lnvl\" };\n"
        "  { DualBg;\n"
        "    bg1 = { type = \"linear\", from = { 0, 0 }, to = { 1, 0 }, stops = { { 0, \"#FF0000\" }, { 1, \"#0000FF\" } } };\n"
        "    bg2 = { type = \"linear\", from = { 0, 0 }, to = { 1, 0 }, stops = { { 0, \"#00FF00\" }, { 1, \"#FFFFFF\" } } };\n"
        "  };\n"
        "}\n";
    MemFsFile_ files[1];
    MemFsCtx_ mctx;
    LnvFileSystem mfs;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvNode p1, p2;
    LnvPropId bg_id = 0u;
    LnvValue v1, v2;

    files[0].path = "dualbg.lnvl";
    files[0].data = k_lib;
    files[0].len = strlen(k_lib);
    mctx.files = files;
    mctx.count = 1u;
    mfs = lnv_file_system_init();
    mfs.open_read = memfs_open_;
    mfs.read = memfs_read_;
    mfs.file_size = memfs_size_;
    mfs.close = memfs_close_;
    mfs.user = &mctx;
    ld.fs = &mfs;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), &ld, &doc, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, NULL, &inst) == LNV_OK);
    p1 = lnv_ui_find(ui, lnv_layout_instance_root(inst), "p1");
    p2 = lnv_ui_find(ui, lnv_layout_instance_root(inst), "p2");
    LNV_REQUIRE(p1.id != 0u && p2.id != 0u);
    LNV_REQUIRE(lnv_ui_find_property(ui, "background", &bg_id) == LNV_OK);
    LNV_REQUIRE(lnv_node_get(ui, p1, bg_id, &v1) == LNV_OK);
    LNV_REQUIRE(lnv_node_get(ui, p2, bg_id, &v2) == LNV_OK);
    LNV_CHECK_EQ_INT(v1.type, LNV_VALUE_BRUSH);
    LNV_CHECK_EQ_INT(v2.type, LNV_VALUE_BRUSH);
    LNV_REQUIRE(v1.u.brush.stop_count == 2u && v1.u.brush.stops != NULL);
    LNV_REQUIRE(v2.u.brush.stop_count == 2u && v2.u.brush.stops != NULL);
    LNV_CHECK_EQ_U64(v1.u.brush.stops[0].color.r, 255u);
    LNV_CHECK_EQ_U64(v1.u.brush.stops[0].color.g, 0u);
    LNV_CHECK_EQ_U64(v2.u.brush.stops[0].color.r, 0u);
    LNV_CHECK_EQ_U64(v2.u.brush.stops[0].color.g, 255u);
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_n_inline_style_uses_parent_theme(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "  { Panel; id = \"child\";\n"
        "    style = style { background = theme \"color.surface\"; };\n"
        "  };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvTheme *pth = NULL;
    LnvThemeToken tok;
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvNode parent = {0u}, child = {0u};
    LnvWidgetClassId pcls = 0u;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvPropId bg_id = 0u;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_ui_find_widget(ui, "Panel", &pcls) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, pcls, &parent) == LNV_OK);
    LNV_REQUIRE(lnv_node_insert_before(ui, lnv_ui_root(ui), parent, (LnvNode){0u}) == LNV_OK);
    memset(&tok, 0, sizeof(tok));
    tok.name = "color.surface";
    tok.value.type = LNV_VALUE_COLOR;
    tok.value.u.color = lnv_color8(0x11u, 0x22u, 0x33u, 0xFFu);
    td.tokens = &tok;
    td.token_count = 1u;
    LNV_REQUIRE(lnv_theme_create(ctx, &td, &pth) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_theme(ui, parent, pth) == LNV_OK);

    /* Smoke test: inst_build_widget_node_ attaches in->ui_node to parent_ui before
     * inst_apply_widget_attrs_, so plain widget nodes already see parent_ui's theme on main. */
    doc = ki299_load_doc_(ctx, k_src, NULL, "b4_n");
    LNV_REQUIRE(doc != NULL);
    idesc.parent = parent;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    child = lnv_node_first_child(ui, lnv_layout_instance_root(inst));
    LNV_REQUIRE(child.id != 0u);
    step_ui_(ui, 200.0f, 100.0f, 16000000);
    LNV_REQUIRE(lnv_ui_find_property(ui, "background", &bg_id) == LNV_OK);
    LNV_REQUIRE(lnv_node_get(ui, child, bg_id, &v) == LNV_OK);
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_BRUSH);
    LNV_CHECK_EQ_U64(v.u.brush.color.r, 0x11u);
    LNV_CHECK_EQ_U64(v.u.brush.color.g, 0x22u);
    LNV_CHECK_EQ_U64(v.u.brush.color.b, 0x33u);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_theme_release(pth);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_o_float_to_int32_overflow_checked(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ TextField; maxLength = 5; text = \"kept\"; }\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    const LnvAllocator *al = NULL;
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *diags = NULL;
    LnvLayoutDiagList *ldiags = NULL;
    LnvLayoutDoc *bdoc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvResult eval_err = LNV_OK;
    LnvPropId text_id = 0u, ml_id = 0u;
    LnvValue tv;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    uint32_t i;
    bool mutated = false;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    al = lnv_context_allocator(ctx);

    /* RFC-0015 §4.3: out-of-range static float->int32 emits diagnostic and skips only that property. */
    LNV_REQUIRE(lnvl_parse(al, k_src, strlen(k_src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    for (i = 0u; i < sdoc->val_count; ++i) {
        if (sdoc->vals[i].kind == LNVL_VALP_INT32 && sdoc->vals[i].u.i32 == 5) {
            sdoc->vals[i].kind = LNVL_VALP_FLOAT;
            sdoc->vals[i].u.f32 = 1e20f;
            mutated = true;
            break;
        }
    }
    LNV_REQUIRE(mutated);
    LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
    lnvl_sema_doc_destroy(sdoc);
    LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &bdoc, &ldiags) == LNV_OK);
    lnv_layout_diag_list_destroy(ldiags);
    lnv_free(al, bin, bin_len, 1u);
    idesc.on_eval_error = b4_err_cb_;
    idesc.user = &eval_err;
    LNV_CHECK_EQ_INT(lnv_layout_instantiate(ui, bdoc, &idesc, &inst), LNV_OK);
    LNV_CHECK_EQ_INT(eval_err, LNV_ERR_OVERFLOW);
    LNV_REQUIRE(inst != NULL);
    LNV_REQUIRE(lnv_ui_find_property(ui, "text", &text_id) == LNV_OK);
    LNV_REQUIRE(lnv_ui_find_property(ui, "maxLength", &ml_id) == LNV_OK);
    LNV_REQUIRE(lnv_node_get(ui, lnv_layout_instance_root(inst), text_id, &tv) == LNV_OK);
    LNV_CHECK(tv.type == LNV_VALUE_STRING && strcmp(tv.u.str.ptr, "kept") == 0);
    LNV_REQUIRE(lnv_node_get(ui, lnv_layout_instance_root(inst), ml_id, &tv) == LNV_OK);
    LNV_CHECK(tv.type == LNV_VALUE_INT32 && tv.u.i == 65536);
    lnv_layout_instance_destroy(inst);
    inst = NULL;
    lnv_layout_doc_release(bdoc);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_o_repeat_float_count_ubsan(void)
{
    static const char k_rep[] =
        "--! lnvl 1\n"
        "{ Column; { Repeat; items = bind \"items\"; { Text; text = bind \"item.t\"; }; }; }\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *rdoc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvValue fv;

    /* Repeat count float -1e20f must produce 0 items without signed int32 UB under UBSan. */
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    memset(&fv, 0, sizeof(fv));
    fv.type = LNV_VALUE_FLOAT;
    fv.u.f = -1e20f;
    LNV_CHECK_OK(lnv_store_set(st, "items.count", &fv));
    rdoc = ki299_load_doc_(ctx, k_rep, NULL, "b4_o_rep");
    LNV_REQUIRE(rdoc != NULL);
    idesc.model = lnv_store_model(st);
    LNV_REQUIRE(lnv_layout_instantiate(ui, rdoc, &idesc, &inst) == LNV_OK);
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, lnv_layout_instance_root(inst)), 0u);
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(rdoc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_p_binary_valp_and_styl_bounds(void)
{
    static const char k_img[] =
        "--! lnvl 1\n{ Column; { Image; source = res \"res://icons/a.png\"; }; { Text; text = \"http://evil/a.png\"; }; }\n";
    static const char k_br[] =
        "--! lnvl 1\n{ Panel; background = { type = \"linear\", from = { 0, 0 }, to = { 1, 0 }, stops = { { 0.2, \"#FFFFFF\" }, { 0.8, \"#000000\" } }, spread = \"pad\" }; }\n";
    static const char k_tr[] =
        "--! lnvl 1\n{ Grid; columns = { \"1*\" }; }\n";
    static const char k_st[] =
        "--! lnvl 1\n{ StyleSheet; rules = { [\"Button\"] = { background = \"#333333\", transition = { duration = \"100ms\", easing = \"easeOut\" } } }; }\n";
    LnvContext *ctx = NULL;
    const LnvAllocator *al = NULL;
    int case_i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    al = lnv_context_allocator(ctx);
    for (case_i = 0; case_i < 5; ++case_i) {
        const char *src = (case_i == 0) ? k_img : ((case_i == 1 || case_i == 2) ? k_br : (case_i == 3 ? k_tr : k_st));
        LnvlCst *cst = NULL;
        LnvlSemaDoc *sdoc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvLayoutDiagList *ldiags = NULL;
        LnvLayoutDoc *bdoc = NULL;
        uint8_t *bin = NULL;
        size_t bin_len = 0u;
        uint32_t i;
        bool mutated = false;

        LNV_REQUIRE(lnvl_parse(al, src, strlen(src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
        LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
        lnvl_sema_diag_list_destroy(diags);
        lnvl_cst_destroy(cst);
        if (case_i == 0) {
            uint32_t bad_str_idx = UINT32_MAX;
            for (i = 0u; i < sdoc->string_count; ++i) {
                if (strcmp(sdoc->strings[i], "http://evil/a.png") == 0) {
                    bad_str_idx = i;
                    break;
                }
            }
            LNV_REQUIRE(bad_str_idx != UINT32_MAX);
            /* Keep RESR valid ("res://icons/a.png"), repoint VALP_IMAGE to non-RESR unsafe string. */
            for (i = 0u; i < sdoc->val_count; ++i) {
                if (sdoc->vals[i].kind == LNVL_VALP_IMAGE) {
                    sdoc->vals[i].u.str_idx = bad_str_idx;
                    mutated = true;
                    break;
                }
            }
        } else if (case_i == 1) {
            for (i = 0u; i < sdoc->val_count; ++i) {
                if (sdoc->vals[i].kind == LNVL_VALP_BRUSH && sdoc->vals[i].u.brush.brush_type != 0u) {
                    sdoc->vals[i].u.brush.p0[0] = NAN;
                    mutated = true;
                    break;
                }
            }
        } else if (case_i == 2) {
            if (sdoc->grad_stop_count >= 2u) {
                sdoc->grad_stops[0].offset = 0.8f;
                sdoc->grad_stops[1].offset = 0.2f;
                mutated = true;
            }
        } else if (case_i == 3) {
            if (sdoc->track_count >= 1u) {
                sdoc->tracks[0].min_size = INFINITY;
                mutated = true;
            }
        } else {
            if (sdoc->style_transition_count >= 1u) {
                sdoc->style_transitions[0].bezier[0] = NAN;
                mutated = true;
            }
        }
        LNV_REQUIRE(mutated);
        LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
        lnvl_sema_doc_destroy(sdoc);
        LNV_CHECK_EQ_INT(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &bdoc, &ldiags), LNV_ERR_INVALID_DATA);
        LNV_CHECK(bdoc == NULL);
        if (bdoc != NULL) lnv_layout_doc_release(bdoc);
        lnv_layout_diag_list_destroy(ldiags);
        lnv_free(al, bin, bin_len, 1u);
    }
    lnv_context_destroy(ctx);
}

static void b4_q_wrong_thread_destroy_(void *user)
{
    LnvLayoutInstance *inst = (LnvLayoutInstance *)user;
    lnv_layout_instance_destroy(inst);
}

static void test_b4_q_destroy_wrong_thread(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvThread *th = NULL;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    doc = ki299_load_doc_(ctx, "--! lnvl 1\n{ Column; }\n", NULL, "b4_q");
    LNV_REQUIRE(doc != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, NULL, &inst) == LNV_OK);
    LNV_REQUIRE(lnv_thread_create(lnv_context_allocator(ctx), b4_q_wrong_thread_destroy_, inst, "b4q", &th) == LNV_OK);
    lnv_thread_join(th);
    LNV_CHECK(lnv_layout_instance_root(inst).id != 0u);
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_r_repeat_prefix_overflow_and_dyn_path(void)
{
    static const char k_dyn[] =
        "--! lnvl 1\n{ Column; { Text; text = bind { \"base[idx + 0]\", mode = \"onetime\" }; }; }\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvResult eval_err = LNV_OK;
    char long_path[252];
    char rep_src[512];
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    memset(long_path, 'p', 248u);
    long_path[248u] = '\0';
    v.type = LNV_VALUE_INT32; v.u.i = 1;
    {
        char cnt_key[260];
        snprintf(cnt_key, sizeof(cnt_key), "%s.count", long_path);
        LNV_CHECK_OK(lnv_store_set(st, cnt_key, &v));
    }
    snprintf(rep_src, sizeof(rep_src),
             "--! lnvl 1\n{ Column; { Repeat; items = bind \"%s\"; { Text; text = bind { \"item.longname\", mode = \"onetime\" }; }; }; }\n",
             long_path);
    idesc.model = lnv_store_model(st);
    idesc.on_eval_error = b4_err_cb_;
    idesc.user = &eval_err;
    doc = ki299_load_doc_(ctx, rep_src, NULL, "b4_r_pref");
    LNV_REQUIRE(doc != NULL);
    /* Instantiation either rejects the >256-byte prefix at build time or during eval. */
    if (lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK) {
        step_ui_(ui, 200.0f, 100.0f, 16000000);
        LNV_CHECK_EQ_INT(eval_err, LNV_ERR_LIMIT_EXCEEDED);
        lnv_layout_instance_destroy(inst);
        inst = NULL;
    }
    lnv_layout_doc_release(doc);

    /* Dynamic path with invalid characters in base string fails cleanly. */
    {
        const LnvAllocator *al = lnv_context_allocator(ctx);
        LnvlCst *cst = NULL;
        LnvlSemaDoc *sdoc = NULL;
        LnvlSemaDiagList *diags = NULL;
        uint8_t *bin = NULL;
        size_t bin_len = 0u;
        LnvLayoutDiagList *ldiags = NULL;
        LNV_REQUIRE(lnvl_parse(al, k_dyn, strlen(k_dyn), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
        LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
        lnvl_sema_diag_list_destroy(diags);
        lnvl_cst_destroy(cst);
        /* Build a direct OP_PUSH_STR("a/ b") + OP_PUSH_I64(0) + OP_INDEX_GET(suf) + OP_RET bytecode. */
        LNV_REQUIRE(sdoc->bcod_count >= 1u && sdoc->bcods[0].str_count >= 1u && sdoc->bcods[0].i64_count >= 1u);
        {
            uint32_t si = sdoc->u32_pool[sdoc->bcods[0].str_start];
            uint32_t old_start = sdoc->bcods[0].code_start;
            uint32_t old_len = sdoc->bcods[0].code_len;
            uint8_t *old_bytes = sdoc->bcod_bytes;
            uint8_t prog[12];
            uint32_t bi = 0u;
            size_t new_str_len = 4u;
            char *bad = (char *)lnv_alloc(al, new_str_len + 1u, 1u);
            LNV_REQUIRE(bad != NULL);
            memcpy(bad, "a/ b", 5u);
            lnv_free(al, sdoc->strings[si], (size_t)sdoc->string_lens[si] + 1u, 1u);
            sdoc->strings[si] = bad;
            sdoc->string_lens[si] = (uint32_t)new_str_len;
            prog[bi++] = LNVL_OP_PUSH_STR; prog[bi++] = 0u; prog[bi++] = 0u;
            prog[bi++] = LNVL_OP_PUSH_I64; prog[bi++] = 0u; prog[bi++] = 0u;
            prog[bi++] = LNVL_OP_INDEX_GET; prog[bi++] = 0u; prog[bi++] = 0u;
            prog[bi++] = LNVL_OP_RET;
            sdoc->bcod_bytes = prog;
            sdoc->bcods[0].code_start = 0u;
            sdoc->bcods[0].code_len = bi;
            sdoc->bcods[0].dep_count = 0u;
            LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
            sdoc->bcod_bytes = old_bytes;
            sdoc->bcods[0].code_start = old_start;
            sdoc->bcods[0].code_len = old_len;
        }
        lnvl_sema_doc_destroy(sdoc);
        eval_err = LNV_OK;
        LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &doc, &ldiags) == LNV_OK);
        lnv_layout_diag_list_destroy(ldiags);
        lnv_free(al, bin, bin_len, 1u);
        if (lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK) {
            step_ui_(ui, 200.0f, 100.0f, 16000000);
            LNV_CHECK_EQ_INT(eval_err, LNV_ERR_INVALID_ARGUMENT);
            lnv_layout_instance_destroy(inst);
        }
        lnv_layout_doc_release(doc);
    }

    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_t_stray_slot_patch(void)
{
    static const char k_old[] = "--! lnvl 1\n{ Column; { Text; text = \"keep\"; }; }\n";
    static const char k_new[] = "--! lnvl 1\n{ Column; { Text; text = \"keep\"; }; { Text; text = \"slot\"; }; }\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    const LnvAllocator *al = NULL;
    LnvLayoutDoc *old_doc = NULL, *new_doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *diags = NULL;
    LnvLayoutDiagList *ldiags = NULL;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    uint32_t i;
    bool mutated = false;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    al = lnv_context_allocator(ctx);
    old_doc = ki299_load_doc_(ctx, k_old, NULL, "b4_t_old");
    LNV_REQUIRE(old_doc != NULL);
    LNV_REQUIRE(lnv_layout_instantiate(ui, old_doc, NULL, &inst) == LNV_OK);

    LNV_REQUIRE(lnvl_parse(al, k_new, strlen(k_new), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    for (i = 0u; i < sdoc->node_count; ++i) {
        if (sdoc->nodes[i].kind == LNVL_SNODE_WIDGET && sdoc->nodes[i].next_sibling_idx == UINT32_MAX &&
            sdoc->nodes[i].parent_idx != UINT32_MAX) {
            sdoc->nodes[i].kind = LNVL_SNODE_SLOT;
            sdoc->nodes[i].prop_count = 0u;
            mutated = true;
            break;
        }
    }
    LNV_REQUIRE(mutated);
    LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
    lnvl_sema_doc_destroy(sdoc);
    LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &new_doc, &ldiags) == LNV_OK);
    lnv_layout_diag_list_destroy(ldiags);
    lnv_free(al, bin, bin_len, 1u);

    LNV_CHECK_EQ_INT(lnv_layout_apply_patch(inst, new_doc, NULL), LNV_OK);
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, lnv_layout_instance_root(inst)), 1u);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(new_doc);
    lnv_layout_doc_release(old_doc);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_v_theme_unknown_enum_fails(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ StyleSheet; rules = { [\"Button\"] = { variant = \"primary\", opacity = 0.5 } }; }\n";
    LnvContext *ctx = NULL;
    const LnvAllocator *al = NULL;
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *diags = NULL;
    LnvLayoutDiagList *ldiags = NULL;
    LnvLayoutDoc *bdoc = NULL;
    LnvTheme *th = NULL;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    uint32_t i;
    bool mutated = false;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    al = lnv_context_allocator(ctx);
    LNV_REQUIRE(lnvl_parse(al, k_src, strlen(k_src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    for (i = 0u; i < sdoc->string_count; ++i) {
        if (strcmp(sdoc->strings[i], "primary") == 0) {
            memcpy(sdoc->strings[i], "bogusxx", 7u);
            mutated = true;
            break;
        }
    }
    LNV_REQUIRE(mutated);
    LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
    lnvl_sema_doc_destroy(sdoc);
    LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &bdoc, &ldiags) == LNV_OK);
    lnv_layout_diag_list_destroy(ldiags);
    lnv_free(al, bin, bin_len, 1u);

    /* RFC-0015 §4.3: unknown enum setter in StyleSheet is skipped; valid setters and theme build succeed. */
    LNV_CHECK_EQ_INT(lnv_layout_doc_create_theme(bdoc, NULL, &th), LNV_OK);
    LNV_REQUIRE(th != NULL);
    {
        LnvUi *ui = NULL;
        LnvWidgetClassId bcls = 0u;
        LnvNode btn = {0u};
        LnvPropId op_id = 0u, var_id = 0u;
        LnvValue v;
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        ki299_register_widgets_(ui);
        LNV_REQUIRE(lnv_ui_find_widget(ui, "Button", &bcls) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, bcls, &btn) == LNV_OK);
        LNV_REQUIRE(lnv_node_insert_before(ui, lnv_ui_root(ui), btn, (LnvNode){0u}) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_theme(ui, btn, th) == LNV_OK);
        step_ui_(ui, 200.0f, 100.0f, 16000000);
        LNV_REQUIRE(lnv_ui_find_property(ui, "opacity", &op_id) == LNV_OK);
        LNV_REQUIRE(lnv_ui_find_property(ui, "variant", &var_id) == LNV_OK);
        LNV_REQUIRE(lnv_node_get(ui, btn, op_id, &v) == LNV_OK);
        LNV_CHECK(v.type == LNV_VALUE_FLOAT && fabs(v.u.f - 0.5) < 1e-4);
        LNV_REQUIRE(lnv_node_get(ui, btn, var_id, &v) == LNV_OK);
        LNV_CHECK(v.type == LNV_VALUE_ENUM && v.u.bits == 1u);
        lnv_ui_destroy(ui);
    }
    lnv_theme_release(th);
    lnv_layout_doc_release(bdoc);
    lnv_context_destroy(ctx);
}

typedef struct Pr388ErrRec_ {
    uint32_t count;
    LnvResult last_err;
} Pr388ErrRec_;

static void pr388_err_cb_(void *user, LnvNode node, LnvPropId prop, LnvResult err, const char *msg)
{
    Pr388ErrRec_ *r = (Pr388ErrRec_ *)user;
    LNV_UNUSED(node); LNV_UNUSED(prop); LNV_UNUSED(msg);
    r->count++;
    r->last_err = err;
}

static void test_pr388_review_fixes(void)
{
    static const char k_tr_ov[] =
        "--! lnvl 1\n"
        "{ Text; text = tr(\"fmt\", bind \"x * 2000000000\"); }\n";
    static const char k_comp_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"AlignedLabel\";\n"
        "    params = { align = \"Enum\" };\n"
        "    { Text; text = \"hi\"; textAlign = param \"align\"; };\n"
        "  };\n"
        "}\n";
    static const char k_comp_enum[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://aligned.lnvl\" };\n"
        "  { AlignedLabel; align = \"center\"; };\n"
        "}\n";
    static const char k_sv_old[] =
        "--! lnvl 1\n"
        "{ ScrollView; { Text; text = \"old\"; }; }\n";
    static const char k_sv_bad[] =
        "--! lnvl 1\n"
        "{ ScrollView; { Text; text = \"a\"; }; { Text; text = \"b\"; }; }\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL, *doc2 = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc;
    LnvLayoutResolveHooks hooks;
    B4TrReentry_ tr;
    Pr388ErrRec_ er;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);

    /* PR #388 #4: tr() int64 arg out of int32 range emits on_eval_error and skips without failing. */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_INT32;
    v.u.i = 2;
    LNV_CHECK_OK(lnv_store_set(st, "x", &v));
    memset(&tr, 0, sizeof(tr));
    memset(&er, 0, sizeof(er));
    hooks = lnv_layout_resolve_hooks_default();
    hooks.resolve_tr = b4_resolve_tr_;
    hooks.user = &tr;
    idesc = lnv_layout_instantiate_desc_default();
    idesc.model = lnv_store_model(st);
    idesc.hooks = &hooks;
    idesc.on_eval_error = pr388_err_cb_;
    idesc.user = &er;
    doc = ki299_load_doc_(ctx, k_tr_ov, NULL, "pr388_tr_ov");
    LNV_REQUIRE(doc != NULL);
    LNV_CHECK_EQ_INT(lnv_layout_instantiate(ui, doc, &idesc, &inst), LNV_OK);
    LNV_REQUIRE(inst != NULL);
    LNV_CHECK_EQ_U64(er.count, 1u);
    LNV_CHECK_EQ_INT(er.last_err, LNV_ERR_OVERFLOW);
    v.u.i = -2;
    LNV_CHECK_OK(lnv_store_set(st, "x", &v));
    step_ui_(ui, 200.0f, 100.0f, 16000000);
    LNV_CHECK_EQ_U64(er.count, 2u);
    LNV_CHECK_EQ_INT(er.last_err, LNV_ERR_OVERFLOW);
    lnv_layout_instance_destroy(inst);
    inst = NULL;
    lnv_layout_doc_release(doc);

    /* PR #388 #5: component enum param resolved against target property ('textAlign'), not param name ('align'). */
    {
        MemFsFile_ files[1];
        MemFsCtx_ mctx;
        LnvFileSystem mfs;
        LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
        LnvLayoutDiagList *ldiags = NULL;
        LnvPropId align_id = 0u;
        LnvNode lbl;
        LnvValue av;
        files[0].path = "aligned.lnvl";
        files[0].data = k_comp_lib;
        files[0].len = strlen(k_comp_lib);
        mctx.files = files;
        mctx.count = 1u;
        mfs = lnv_file_system_init();
        mfs.open_read = memfs_open_;
        mfs.read = memfs_read_;
        mfs.file_size = memfs_size_;
        mfs.close = memfs_close_;
        mfs.user = &mctx;
        ld.fs = &mfs;
        ld.source_name = "pr388_comp_enum";
        LNV_REQUIRE(lnv_layout_load_text(ctx, k_comp_enum, strlen(k_comp_enum), &ld, &doc, &ldiags) == LNV_OK);
        lnv_layout_diag_list_destroy(ldiags);
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, NULL, &inst) == LNV_OK);
        lbl = lnv_node_first_child(ui, lnv_layout_instance_root(inst));
        LNV_REQUIRE(lbl.id != 0u);
        LNV_REQUIRE(lnv_ui_find_property(ui, "textAlign", &align_id) == LNV_OK);
        LNV_REQUIRE(lnv_node_get(ui, lbl, align_id, &av) == LNV_OK);
        LNV_CHECK(av.type == LNV_VALUE_ENUM && av.u.bits == LNV_TEXT_ALIGN_CENTER);
        lnv_layout_instance_destroy(inst);
        inst = NULL;
        lnv_layout_doc_release(doc);
    }

    /* PR #373 #8: single-child container patched with 2 children fails without detaching old UI child. */
    {
        static const char k_col_two[] =
            "--! lnvl 1\n"
            "{ Column; { Text; text = \"a\"; }; { Text; text = \"b\"; }; }\n";
        const LnvAllocator *al = lnv_context_allocator(ctx);
        LnvlCst *cst = NULL;
        LnvlSemaDoc *sdoc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvLayoutDiagList *ldiags = NULL;
        uint8_t *bin = NULL;
        size_t bin_len = 0u;
        uint32_t i;
        bool mutated = false;
        doc = ki299_load_doc_(ctx, k_sv_old, NULL, "pr388_sv_old");
        LNV_REQUIRE(doc != NULL);
        LNV_REQUIRE(lnvl_parse(al, k_col_two, strlen(k_col_two), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
        LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
        lnvl_sema_diag_list_destroy(diags);
        lnvl_cst_destroy(cst);
        for (i = 0u; i < sdoc->string_count; ++i) {
            if (strcmp(sdoc->strings[i], "Column") == 0) {
                char *sv_name = (char *)lnv_alloc(al, 11u, 1u);
                LNV_REQUIRE(sv_name != NULL);
                memcpy(sv_name, "ScrollView", 11u);
                lnv_free(al, sdoc->strings[i], (size_t)sdoc->string_lens[i] + 1u, 1u);
                sdoc->strings[i] = sv_name;
                sdoc->string_lens[i] = 10u;
                mutated = true;
                break;
            }
        }
        LNV_REQUIRE(mutated);
        LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
        lnvl_sema_doc_destroy(sdoc);
        LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &doc2, &ldiags) == LNV_OK);
        lnv_layout_diag_list_destroy(ldiags);
        lnv_free(al, bin, bin_len, 1u);
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, NULL, &inst) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_layout_apply_patch(inst, doc2, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, lnv_layout_instance_root(inst)), 1u);
        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc2);
        lnv_layout_doc_release(doc);
        (void)k_sv_bad;
    }

    /* PR #373 #12: b4_realloc_ with new_size == 0 frees old block cleanly. */
    {
        B4TrackAlloc_ ta;
        LnvAllocator al;
        void *p;
        b4_alloc_init_(&ta, &al);
        p = al.alloc(al.user, 32u, 8u);
        LNV_REQUIRE(p != NULL);
        LNV_CHECK(al.realloc(al.user, p, 32u, 0u, 8u) == NULL);
        LNV_CHECK_EQ_U64(ta.size_mismatches, 0u);
    }

    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_b4_w_bytes_huge_and_enc_limit(void)
{
    static const char k_src[] =
        "--! lnvl 1\n{ Column; { Text; id = \"t\"; text = bind \"bytes(n)\"; }; }\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvNode tn;
    LnvPropId tid = 0u;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    ki299_register_widgets_(ui);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v.type = LNV_VALUE_FLOAT; v.u.f = 1.1e29f;
    LNV_CHECK_OK(lnv_store_set(st, "n", &v));
    doc = ki299_load_doc_(ctx, k_src, NULL, "b4_w");
    LNV_REQUIRE(doc != NULL);
    idesc.model = lnv_store_model(st);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    step_ui_(ui, 200.0f, 100.0f, 16000000);
    tn = lnv_ui_find(ui, lnv_layout_instance_root(inst), "t");
    LNV_REQUIRE(tn.id != 0u);
    LNV_REQUIRE(lnv_ui_find_property(ui, "text", &tid) == LNV_OK);
    LNV_REQUIRE(lnv_node_get(ui, tn, tid, &v) == LNV_OK);
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_STRING);
    LNV_CHECK(v.u.str.ptr != NULL && strstr(v.u.str.ptr, "TiB") != NULL);
    LNV_CHECK(v.u.str.ptr != NULL && strcmp(v.u.str.ptr, "0.0 TiB") != 0);
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);

    /* Encoder rejects oversized string payload with LNV_ERR_LIMIT_EXCEEDED without 16 MiB alloc. */
    {
        const LnvAllocator *al = lnv_context_allocator(ctx);
        LnvlCst *cst = NULL;
        LnvlSemaDoc *sdoc = NULL;
        LnvlSemaDiagList *diags = NULL;
        uint8_t *bin = NULL;
        size_t bin_len = 0u;
        uint32_t orig_len;
        char *orig_ptr;
        LNV_REQUIRE(lnvl_parse(al, "--! lnvl 1\n{ Text; text = \"x\"; }\n", 33u, LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
        LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
        lnvl_sema_diag_list_destroy(diags);
        lnvl_cst_destroy(cst);
        LNV_REQUIRE(sdoc->string_count > 1u);
        orig_ptr = sdoc->strings[1];
        orig_len = sdoc->string_lens[1];
        sdoc->string_lens[1] = LNVLB_MAX_FILE_BYTES + 16u;
        LNV_CHECK_EQ_INT(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(bin == NULL);
        sdoc->strings[1] = orig_ptr;
        sdoc->string_lens[1] = orig_len;
        lnvl_sema_doc_destroy(sdoc);
    }
    lnv_context_destroy(ctx);
}

static uint32_t g_ki1104_tr_calls_ = 0u;

static LnvResult ki1104_count_tr_cb_(void *user, const char *key,
                                       const LnvValue *args, uint32_t argc,
                                       LnvStrBuf *out_utf8)
{
    LNV_UNUSED(user);
    LNV_UNUSED(args);
    LNV_UNUSED(argc);
    g_ki1104_tr_calls_++;
    return lnv_strbuf_append_cstr(out_utf8, key != NULL ? key : "");
}

static void ki1104_eval_err_cb_(void *user, LnvNode node, LnvPropId prop,
                                LnvResult error, const char *message)
{
    LNV_UNUSED(user);
    LNV_UNUSED(node);
    LNV_UNUSED(prop);
    fprintf(stderr, "ki1104 eval err: code=%d msg=%s\n", (int)error, message != NULL ? message : "");
}

/* KI-1104: (1) chained LNVL_OP_CONCAT must not blow up vm->str_scratch with O(N^2) copies;
 * (2) static tr() in inst_apply_widget_attrs_ must invoke resolve_tr only once (not in both Phase 1 and Phase 2). */
static void test_ki1104_concat_scratch_and_single_tr_call(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvStore *store = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    LnvStrBuf src;
    char chunk[1001];
    LnvNode n_cat, n_tr;
    const char *got;
    uint32_t i;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    memset(chunk, 'x', 1000u);
    chunk[1000] = '\0';
    {
        LnvValue vc = mk_str_(chunk);
        LNV_CHECK_OK(lnv_store_set(store, "chunk", &vc));
    }

    /* Build bind expr chaining 50 x 1000-byte chunks (final length = 50,000 < 64 KiB;
     * old code re-copied both sides on every concat: ~1.275 MiB > 1 MiB scratch limit). */
    lnv_strbuf_init(&src, lnv_default_allocator());
    LNV_REQUIRE(lnv_strbuf_append_cstr(&src, "--! lnvl 1\n{ Column;\n    { Text; id = \"cat\"; text = bind \"chunk") == LNV_OK);
    for (i = 1u; i < 50u; ++i) {
        LNV_REQUIRE(lnv_strbuf_append_cstr(&src, " .. chunk") == LNV_OK);
    }
    LNV_REQUIRE(lnv_strbuf_append_cstr(&src, "\"; };\n    { Text; id = \"lbl\"; text = tr(\"hello\"); };\n}\n") == LNV_OK);

    LNV_REQUIRE(lnv_layout_load_text(ctx, lnv_strbuf_cstr(&src), src.len, NULL, &doc, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    lnv_strbuf_destroy(&src);

    g_ki1104_tr_calls_ = 0u;
    hooks.resolve_tr = ki1104_count_tr_cb_;
    idesc.model = lnv_store_model(store);
    idesc.hooks = &hooks;
    idesc.on_eval_error = ki1104_eval_err_cb_;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    n_cat = lnv_ui_find(ui, lnv_ui_root(ui), "cat");
    LNV_REQUIRE(n_cat.id != 0u);
    got = lnv_node_get_string(ui, n_cat, LNV_PROP_TEXT, NULL);
    LNV_REQUIRE(got != NULL);
    LNV_CHECK_EQ_U64(strlen(got), 50000u);

    n_tr = lnv_ui_find(ui, lnv_ui_root(ui), "lbl");
    LNV_REQUIRE(n_tr.id != 0u);
    got = lnv_node_get_string(ui, n_tr, LNV_PROP_TEXT, NULL);
    LNV_CHECK(got != NULL && strcmp(got, "hello") == 0);
    LNV_CHECK_EQ_U64(g_ki1104_tr_calls_, 1u);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    lnv_store_destroy(store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Shadows & Filters (T6-FX-10a, RFC-0029 §6.4.6) ========================================= */

/* What `uses = { "res://fx.lnvl" }` finds. */
static const char k_fx_lib_[] =
    "--! lnvl 1\n"
    "{ Library;\n"
    "  { Theme; name = \"U\"; tokens = { [\"my.shadow\"] = { { y = 1, color = \"#000\" } } }; };\n"
    "  { Component; name = \"Card\"; params = { look = { type = \"Shadows\", default = { { y = 3, color = \"#000\" } } },\n"
    "                                         glass = \"Filters\" };\n"
    "    { Panel; id = \"body\"; boxShadow = param \"look\"; backdropFilter = param \"glass\"; };\n"
    "  };\n"
    "  { Component; name = \"Inner\"; params = { look = \"Shadows\" }; { Panel; id = \"in\"; boxShadow = param \"look\"; }; };\n"
    "  { Component; name = \"Outer\"; params = { look = \"Shadows\", align = \"Enum\" }; { Column; { Inner; look = param \"look\"; };\n"
    "    { Panel; id = \"late\"; when = bind \"on\"; boxShadow = param \"look\"; };\n"
    "    { Text; id = \"lateText\"; when = bind \"on\"; textAlign = param \"align\"; }; }; };\n"
    "}\n";

static const char *fx_lib_ = k_fx_lib_;   /* what is in fx.lnvl */

static bool fx_exists_(void *user, const char *path)
{
    LNV_UNUSED(user);
    return strcmp(path, "fx.lnvl") == 0;
}

static LnvResult fx_read_(void *user, const char *path, const LnvAllocator *alloc, char **out, size_t *out_len)
{
    if (!fx_exists_(user, path)) return LNV_ERR_NOT_FOUND;
    *out_len = strlen(fx_lib_);
    *out = (char *)lnv_alloc(alloc, *out_len + 1u, 1u);
    if (*out == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(*out, fx_lib_, *out_len + 1u);
    return LNV_OK;
}

static LnvResult fx_load_text_(LnvContext *ctx, const char *src, LnvLayoutDoc **doc, LnvLayoutDiagList **diags)
{
    static MemFsFile_ file;
    static MemFsCtx_ mctx;
    LnvFileSystem mfs = lnv_file_system_init();
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    file.path = "fx.lnvl";
    file.data = fx_lib_;
    file.len = strlen(fx_lib_);
    mctx.files = &file;
    mctx.count = 1u;
    mfs.open_read = memfs_open_;
    mfs.read = memfs_read_;
    mfs.file_size = memfs_size_;
    mfs.close = memfs_close_;
    mfs.user = &mctx;
    ld.fs = &mfs;
    return lnv_layout_load_text(ctx, src, strlen(src), &ld, doc, diags);
}

static void fx_compile_(const char *src, uint8_t **out_bytes, size_t *out_len)
{
    const LnvAllocator *al = lnv_default_allocator();
    LnvlSemaResResolver rr;
    LnvlSemaOptions opts;
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    memset(&rr, 0, sizeof(rr));
    memset(&opts, 0, sizeof(opts));
    rr.exists = fx_exists_;
    rr.read_all = fx_read_;
    opts.res_resolver = &rr;
    LNV_REQUIRE(lnvl_parse(al, src, strlen(src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, &opts, &sdoc, NULL) == LNV_OK);
    lnvl_cst_destroy(cst);
    LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, out_bytes, out_len) == LNV_OK);
    lnvl_sema_doc_destroy(sdoc);
}

static LnvLayoutDoc *fx_load_(LnvContext *ctx, const char *src, bool binary)
{
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    if (binary) {
        uint8_t *bytes = NULL;
        size_t len = 0u;
        fx_compile_(src, &bytes, &len);
        LNV_CHECK_OK(lnv_layout_load_binary(ctx, bytes, len, NULL, &doc, &diags));
        lnv_free(lnv_default_allocator(), bytes, len, 1u);
    } else {
        LNV_CHECK_OK(fx_load_text_(ctx, src, &doc, &diags));
        if (diags != NULL && lnv_layout_diag_count(diags) > 0u) {
            LnvLayoutDiag d;
            (void)lnv_layout_diag_get(diags, 0u, &d);
            lnv_test_failf(__FILE__, __LINE__, "%s: %s", d.code, d.message);
        }
    }
    lnv_layout_diag_list_destroy(diags);
    return doc;
}

static LnvValue fx_get_(LnvUi *ui, const char *path, LnvPropId prop)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(ui, lnv_ui_find(ui, lnv_ui_root(ui), path), prop, &v));
    return v;
}

static float fx_y_(LnvUi *ui, const char *path)
{
    LnvValue v = fx_get_(ui, path, LNV_PROP_BOX_SHADOW);
    return v.type == LNV_VALUE_SHADOWS && v.u.shadows.count > 0u ? v.u.shadows.items[0].offset.y : -1.0f;
}

static void test_effects(void)
{
    static const char k_theme[] =
        "--! lnvl 1\n"
        "{ Theme; name = \"Fx\";\n"
        "  tokens = { [\"my.shadow\"] = { { y = 7, blur = 9, color = \"#00000080\" }, { y = 1, color = \"#FFFFFF\", inset = true } },\n"
        "             [\"my.glass\"] = { { type = \"blur\", sigma = 20 } } };\n"
        "  rules = { [\"Panel.card\"] = { boxShadow = theme \"my.shadow\", backdropFilter = theme \"my.glass\" },\n"
        "            [\"Panel.card:selected\"] = { boxShadow = { { y = 17, blur = 9, color = \"#00000080\" } },\n"
        "                                         transition = { duration = 100, easing = \"linear\" } } };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://fx.lnvl\" };\n"
        "    { Panel; id = \"a\"; boxShadow = { { x = 1, y = 2, blur = 3, spread = 4, color = \"#05060708\" }, { color = \"#000\", inset = true } };\n"
        "      filter = { { type = \"saturate\", amount = 0 }, { type = \"brightness\", amount = 0.5 }, { type = \"contrast\", amount = 2 },\n"
        "        { type = \"dropShadow\", x = 1, y = 2, sigma = 3, spread = 4, color = \"#010203\", intensity = 5 },\n"
        "        { type = \"innerShadow\", sigma = 6, color = \"#010203\" }, { type = \"outline\", outer = 1, inner = 2, color = \"#010203\" },\n"
        "        { type = \"noise\", amount = 0.5, size = 3, seed = 7, color = true }, { type = \"blur\", sigma = 8 },\n"
        "        { type = \"bloom\", radius = 12, intensity = 3, threshold = 0.75, softKnee = 0.25, tint = \"#0A141E28\" } }; };\n"
        "    { Panel; id = \"b\"; class = \"card\"; };\n"
        "    { Panel; id = \"c\"; class = \"card\"; boxShadow = {}; };\n"
        "    { Card; id = \"d\"; };\n"
        "    { Card; id = \"e\"; look = { { y = 5, color = \"#000\" } }; glass = { { type = \"blur\", sigma = 4 } }; };\n"
        "}\n";
    static const char k_new[] =
        "--! lnvl 1\n{ Column; { Panel; id = \"a\"; boxShadow = { { y = %d, color = \"#000\" } };\n"
        "  filter = { { type = \"blur\", sigma = 2 } }; }; { Panel; id = \"b\"; class = \"card\"; }; }\n";
    int binary;
    for (binary = 0; binary < 2; ++binary) {
        TestAllocCtx_ tac;
        LnvAllocator tal;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvLayoutDoc *theme_doc, *doc, *next;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutPatchStats stats;
        LnvTheme *th = NULL;
        LnvValue v;
        const LnvFilterOp *o;
        LnvFilterOp want[3];
        char src[512];
        ta_init_(&tac, &tal);
        cd.allocator = &tal;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
        theme_doc = fx_load_(ctx, k_theme, binary != 0);
        LNV_CHECK_OK(lnv_layout_doc_create_theme(theme_doc, NULL, &th));
        lnv_layout_doc_release(theme_doc);              /* the theme has its own copy */
        LNV_CHECK_OK(lnv_ui_set_theme(ui, th));
        lnv_theme_release(th);
        doc = fx_load_(ctx, k_ui, binary != 0);
        LNV_REQUIRE(doc != NULL);
        LNV_CHECK_OK(lnv_layout_instantiate(ui, doc, NULL, &inst));
        lnv_layout_doc_release(doc);
        step_ui_(ui, 400.0f, 300.0f, 16000000LL);

        v = fx_get_(ui, "a", LNV_PROP_BOX_SHADOW);
        LNV_REQUIRE(v.type == LNV_VALUE_SHADOWS && v.u.shadows.count == 2u);
        LNV_CHECK(v.u.shadows.items[0].offset.x == 1.0f && v.u.shadows.items[0].offset.y == 2.0f &&
                  v.u.shadows.items[0].blur == 3.0f && v.u.shadows.items[0].spread == 4.0f &&
                  v.u.shadows.items[0].color.r == 5u && v.u.shadows.items[0].color.a == 8u && v.u.shadows.items[0].flags == 0u);
        LNV_CHECK_EQ_INT(v.u.shadows.items[1].flags, LNV_UI_SHADOW_INSET);
        v = fx_get_(ui, "a", LNV_PROP_FILTER);
        LNV_REQUIRE(v.type == LNV_VALUE_FILTERS && v.u.filters.count == 9u);
        o = v.u.filters.items;
        want[0] = lnv_filter_saturate(0.0f);
        want[1] = lnv_filter_gain_offset(0.5f, 0.0f);
        want[2] = lnv_filter_gain_offset(2.0f, -0.5f);
        LNV_CHECK(memcmp(&o[0].u.matrix, &want[0].u.matrix, sizeof(want[0].u.matrix)) == 0);
        LNV_CHECK(memcmp(&o[1].u.matrix, &want[1].u.matrix, sizeof(want[1].u.matrix)) == 0);
        LNV_CHECK(memcmp(&o[2].u.matrix, &want[2].u.matrix, sizeof(want[2].u.matrix)) == 0);
        LNV_CHECK(o[3].kind == LNV_FILTER_DROP_SHADOW && o[3].u.shadow.offset.x == 1.0f && o[3].u.shadow.offset.y == 2.0f &&
                  o[3].u.shadow.sigma == 3.0f && o[3].u.shadow.spread == 4.0f && o[3].u.shadow.intensity == 5.0f &&
                  o[3].u.shadow.color.b == 3u);
        LNV_CHECK(o[4].kind == LNV_FILTER_INNER_SHADOW && o[4].u.shadow.sigma == 6.0f && o[4].u.shadow.intensity == 1.0f);
        LNV_CHECK(o[5].kind == LNV_FILTER_OUTLINE && o[5].u.outline.outer == 1.0f && o[5].u.outline.inner == 2.0f);
        LNV_CHECK(o[6].kind == LNV_FILTER_NOISE && o[6].u.noise.amount == 0.5f && o[6].u.noise.size == 3.0f &&
                  o[6].u.noise.seed == 7u && o[6].u.noise.flags == LNV_FILTER_NOISE_COLOR);
        LNV_CHECK(o[7].kind == LNV_FILTER_GAUSSIAN_BLUR && o[7].u.blur.sigma_x == 8.0f && o[7].u.blur.sigma_y == 8.0f);
        LNV_CHECK(o[8].kind == LNV_FILTER_BLOOM && o[8].u.bloom.radius == 12.0f && o[8].u.bloom.intensity == 3.0f &&
                  o[8].u.bloom.threshold == 0.75f && o[8].u.bloom.soft_knee == 0.25f && o[8].u.bloom.tint.r == 10u &&
                  o[8].u.bloom.tint.a == 40u && o[8].u.bloom.flags == 0u);

        /* Theme, empty on purpose, parameters. */
        LNV_CHECK_NEAR(fx_y_(ui, "b"), 7.0f, 0.0f);
        LNV_CHECK_EQ_INT(fx_get_(ui, "b", LNV_PROP_BACKDROP_FILTER).u.filters.count, 1u);
        LNV_CHECK_EQ_INT(fx_get_(ui, "c", LNV_PROP_BOX_SHADOW).u.shadows.count, 0u);
        LNV_CHECK_NEAR(fx_y_(ui, "d"), 3.0f, 0.0f);
        LNV_CHECK_NEAR(fx_y_(ui, "e"), 5.0f, 0.0f);
        LNV_CHECK_EQ_INT(fx_get_(ui, "d", LNV_PROP_BACKDROP_FILTER).u.filters.count, 0u);
        LNV_CHECK_EQ_INT(fx_get_(ui, "e", LNV_PROP_BACKDROP_FILTER).u.filters.count, 1u);
        LNV_CHECK_OK(lnv_node_set_state(ui, lnv_ui_find(ui, lnv_ui_root(ui), "b"), LNV_STATE_SELECTED, true));
        step_ui_(ui, 400.0f, 300.0f, 32000000LL);
        step_ui_(ui, 400.0f, 300.0f, 82000000LL);
        LNV_CHECK_NEAR(fx_y_(ui, "b"), 12.0f, 0.01f);

        /* Hot reload: what has not changed is left alone. */
        (void)snprintf(src, sizeof(src), k_new, 21);
        next = fx_load_(ctx, src, binary != 0);
        memset(&stats, 0, sizeof(stats));
        LNV_CHECK_OK(lnv_layout_apply_patch(inst, next, &stats));
        lnv_layout_doc_release(next);
        LNV_CHECK_NEAR(fx_y_(ui, "a"), 21.0f, 0.0f);
        (void)snprintf(src, sizeof(src), k_new, 22);
        next = fx_load_(ctx, src, binary != 0);
        memset(&stats, 0, sizeof(stats));
        LNV_CHECK_OK(lnv_layout_apply_patch(inst, next, &stats));
        lnv_layout_doc_release(next);
        LNV_CHECK_NEAR(fx_y_(ui, "a"), 22.0f, 0.0f);
        LNV_CHECK_EQ_INT(stats.properties_updated, 1u);
        LNV_CHECK_EQ_INT(fx_get_(ui, "a", LNV_PROP_FILTER).u.filters.count, 1u);

        lnv_layout_instance_destroy(inst);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        LNV_CHECK_EQ_U64(tac.alloc_calls, tac.free_calls);
    }
}

/* A token of the theme as the argument of a component: the theme may go before the component does. */
static void test_effects_param_token(void)
{
    static const char k_theme[] = "--! lnvl 1\n{ Theme; name = \"T\"; tokens = { [\"my.shadow\"] = { { y = %d, color = \"#000\" } } }; }\n";
    static const char k_ui[] =
        "--! lnvl 1\n{ Column; uses = { \"res://fx.lnvl\" };\n"
        "  { Outer; look = theme \"my.shadow\"; align = \"center\"; }; { Panel; id = \"p\"; boxShadow = theme \"my.shadow\"; }; }\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvLayoutDoc *doc;
    LnvStore *store = NULL;
    LnvValue v;
    int i;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
    doc = fx_load_(ctx, k_ui, false);
    LNV_REQUIRE(doc != NULL);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    v = mk_bool_(false);
    LNV_CHECK_OK(lnv_store_set(store, "on", &v));
    idesc.model = lnv_store_model(store);
    for (i = 0; i < 2; ++i) {
        char src[256];
        LnvLayoutDoc *td;
        LnvTheme *th = NULL;
        (void)snprintf(src, sizeof(src), k_theme, 7 + i);
        td = fx_load_(ctx, src, false);
        LNV_CHECK_OK(lnv_layout_doc_create_theme(td, NULL, &th));
        lnv_layout_doc_release(td);
        LNV_CHECK_OK(lnv_ui_set_theme(ui, th));
        lnv_theme_release(th);
        if (i == 0) {
            LNV_CHECK_OK(lnv_layout_instantiate(ui, doc, &idesc, &inst));
        } else {
            v = mk_bool_(true);
            LNV_CHECK_OK(lnv_store_set(store, "on", &v));
        }
        step_ui_(ui, 400.0f, 300.0f, 16000000LL * (i + 1));
        v = fx_get_(ui, "in", LNV_PROP_BOX_SHADOW);
        LNV_CHECK_EQ_INT(v.u.shadows.count, 1u);
        v = fx_get_(ui, "p", LNV_PROP_BOX_SHADOW);
        LNV_CHECK_EQ_INT(v.u.shadows.count, 1u);
        if (i == 0) {
            LNV_CHECK_NEAR(fx_y_(ui, "in"), 7.0f, 0.0f);
            LNV_CHECK_NEAR(fx_y_(ui, "p"), 7.0f, 0.0f);
        } else {
            LNV_CHECK_NEAR(fx_y_(ui, "late"), 8.0f, 0.0f);
            LNV_CHECK_EQ_INT(fx_get_(ui, "lateText", LNV_PROP_TEXT_ALIGN).u.bits, LNV_TEXT_ALIGN_CENTER);
        }
    }
    LNV_CHECK_OK(lnv_layout_apply_patch(inst, doc, NULL));
    LNV_CHECK_NEAR(fx_y_(ui, "in"), 8.0f, 0.0f);
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    lnv_store_destroy(store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* Many setters may name one list, and the theme copies it for each. */
static void test_effects_amplification(void)
{
    static const char k_theme[] = "--! lnvl 1\n{ Theme; name = \"A\"; rules = { [\"Panel\"] = { filter = { { type = \"blur\", sigma = 1 } } } }; }\n";
    const LnvAllocator *al = lnv_default_allocator();
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *diags = NULL;
    LnvlSemaStyleSetter *ns;
    LnvContext *ctx = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvTheme *th = NULL;
    uint8_t *bin = NULL;
    size_t len = 0u;
    uint32_t i;
    const uint32_t setters = 5000u;
    LNV_REQUIRE(lnvl_parse(al, k_theme, strlen(k_theme), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    LNV_REQUIRE(sdoc->effect_count == 1u && sdoc->effect_cap >= 1u && sdoc->style_setter_count == 1u);
    {
        LnvlSemaEffect *ne = (LnvlSemaEffect *)lnv_alloc(al, 16u * sizeof(*ne), LNV_ALIGNOF(LnvlSemaEffect));
        LNV_REQUIRE(ne != NULL);
        for (i = 0u; i < 16u; ++i) ne[i] = sdoc->effects[0];
        lnv_free(al, sdoc->effects, (size_t)sdoc->effect_cap * sizeof(*ne), LNV_ALIGNOF(LnvlSemaEffect));
        sdoc->effects = ne;
        sdoc->effect_count = sdoc->effect_cap = 16u;
        for (i = 0u; i < sdoc->val_count; ++i) {
            if (sdoc->vals[i].kind == LNVL_VALP_FILTERS) sdoc->vals[i].u.list.count = 16u;
        }
    }
    ns = (LnvlSemaStyleSetter *)lnv_alloc(al, (size_t)setters * sizeof(*ns), LNV_ALIGNOF(LnvlSemaStyleSetter));
    LNV_REQUIRE(ns != NULL);
    for (i = 0u; i < setters; ++i) ns[i] = sdoc->style_setters[0];
    lnv_free(al, sdoc->style_setters, (size_t)sdoc->style_setter_cap * sizeof(*ns), LNV_ALIGNOF(LnvlSemaStyleSetter));
    sdoc->style_setters = ns;
    sdoc->style_setter_count = sdoc->style_setter_cap = setters;
    sdoc->style_rules[0].setter_count = setters;
    LNV_REQUIRE(lnvl_binary_encode(sdoc, true, al, &bin, &len) == LNV_OK);
    lnvl_sema_doc_destroy(sdoc);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, len, NULL, &doc, NULL) == LNV_OK);
    lnv_free(al, bin, len, 1u);
    LNV_CHECK_EQ_INT(lnv_layout_doc_create_theme(doc, NULL, &th), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(th == NULL);
    lnv_layout_doc_release(doc);
    lnv_context_destroy(ctx);
}

static void test_effects_oom(void)
{
    static const char k_ui[] =
        "--! lnvl 1\n{ Column; uses = { \"res://fx.lnvl\" }; { Card; id = \"d\"; look = { { y = 5, color = \"#000\" } }; };\n"
        "    { Panel; id = \"a\"; filter = { { type = \"blur\", sigma = 1 }, { type = \"noise\", amount = 1 } }; }; }\n";
    bool done = false;
    uint8_t *bytes = NULL;
    size_t len = 0u;
    int64_t k;
    fx_compile_(k_ui, &bytes, &len);
    for (k = 0; k < 2000 && !done; ++k) {
        TestAllocCtx_ tac;
        LnvAllocator tal;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvResult r;
        ta_init_(&tac, &tal);
        cd.allocator = &tal;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
        tac.fail_after = k / 2;
        tac.only_once = (k & 1) != 0;
        r = lnv_layout_load_binary(ctx, bytes, len, NULL, &doc, NULL);
        if (r == LNV_OK) r = lnv_layout_instantiate(ui, doc, NULL, &inst);
        tac.fail_after = -1;
        if (r == LNV_OK) {
            LNV_CHECK_NEAR(fx_y_(ui, "d"), 5.0f, 0.0f);
            LNV_CHECK_EQ_INT(fx_get_(ui, "a", LNV_PROP_FILTER).u.filters.count, 2u);
            lnv_layout_instance_destroy(inst);
            done = !tac.failed_once;
        } else {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
        }
        lnv_layout_doc_release(doc);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        LNV_CHECK_EQ_U64(tac.alloc_calls, tac.free_calls);
    }
    LNV_CHECK(done);
    lnv_free(lnv_default_allocator(), bytes, len, 1u);
}

/* ==== onDrop in a layout (RFC-0040 §4.4) ====================================================== */

typedef struct DropRec_ {
    LnvNode source;
    uint32_t starts, finishes, named, handled, commands;
    LnvDragAction action;
    bool remove_source;
    LnvLayoutInstance *kill;     /* destroyed when the drag leaves or is dropped */
} DropRec_;

static void drop_pointer_(LnvUi *ui, LnvEventType type, float x, float y, int64_t *t)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    *t += 16 * LNV_NS_PER_MS;
    ev.type = type;
    ev.timestamp_ns = *t;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    step_ui_(ui, 640.0f, 480.0f, *t);
}

static void drop_source_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DropRec_ *r = (DropRec_ *)user;
    if (ev->type == LNV_UI_EVENT_DRAG_PREPARE) {
        LnvUiDragDesc d = lnv_ui_drag_desc_default();
        d.local_type = "app/card";
        if (lnv_ui_start_drag(ui, r->source, &d) == LNV_OK) r->starts++;
    } else {
        const LnvDragFinishEventArgs *a = (const LnvDragFinishEventArgs *)ev->args;
        r->finishes++;
        r->action = a->action;
        r->remove_source = a->remove_source;
    }
}

static void drop_named_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_CHECK_EQ_U64(ev->type, LNV_UI_EVENT_DROP);
    ((DropRec_ *)user)->named++;
}

static void drop_handled_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((DropRec_ *)user)->handled++;
}

static void drop_kill_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DropRec_ *r = (DropRec_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    lnv_layout_instance_destroy(r->kill);
}

static void drop_command_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    ((DropRec_ *)user)->commands++;
}

/* The source deletes its original after a move. It must not when the layout names a handler or a command that is not
 * there: then nobody has the content. */
static void test_drop_without_a_handler(void)
{
    static const char by_name[] = "--! lnvl 1\n{ Panel; id = \"box\"; width = 80; height = 60; dropTypes = \"app/card\"; "
                                  "onDrop = \"onBoxDrop\"; }\n";
    static const char by_command[] = "--! lnvl 1\n{ Panel; id = \"box\"; width = 80; height = 60; dropTypes = \"app/card\"; "
                                     "onDrop = cmd \"box.take\"; }\n";
    enum { NOBODY, NAMED, NO_COMMAND, COMMAND, COMMAND_OFF, ANOTHER, INSTANCE_GONE, CASES };
    int k;
    for (k = 0; k < CASES; ++k) {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutInstantiateDesc id = lnv_layout_instantiate_desc_default();
        LnvCommandDesc cd = lnv_command_desc_default();
        LnvCommand cmd = { 0u };
        LnvNode board, box;
        const char *src = k == NO_COMMAND || k == COMMAND || k == COMMAND_OFF ? by_command : by_name;
        DropRec_ r;
        bool taken = k == NAMED || k == COMMAND || k == ANOTHER;
        int64_t t = 0;
        memset(&r, 0, sizeof(r));
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
        LNV_CHECK_OK(lnv_ui_enable_drag_drop(ui, NULL));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &board));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), board));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &r.source));
        LNV_CHECK_OK(lnv_node_append(ui, board, r.source));
        LNV_CHECK_OK(lnv_node_set_length(ui, r.source, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, r.source, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
        LNV_CHECK_OK(lnv_node_on(ui, r.source, LNV_UI_EVENT_DRAG_PREPARE, 0u, drop_source_, &r, NULL));
        LNV_CHECK_OK(lnv_node_on(ui, r.source, LNV_UI_EVENT_DRAG_FINISH, 0u, drop_source_, &r, NULL));
        LNV_REQUIRE(lnv_layout_load_text(ctx, src, strlen(src), NULL, &doc, NULL) == LNV_OK);
        id.parent = board;
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &id, &inst) == LNV_OK);
        box = lnv_layout_instance_root(inst);
        LNV_CHECK_OK(lnv_node_set_length(ui, box, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(100.0f)));
        if (k == NAMED) LNV_CHECK_OK(lnv_ui_register_handler(ui, "onBoxDrop", drop_named_, &r));
        if (k == COMMAND || k == COMMAND_OFF) {
            cd.name = "box.take";
            cd.execute = drop_command_;
            cd.user = &r;
            LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &cmd));
            lnv_ui_command_set_enabled(ui, cmd, k == COMMAND);
        }
        if (k == ANOTHER) LNV_CHECK_OK(lnv_node_on(ui, box, LNV_UI_EVENT_DROP, 0u, drop_handled_, &r, NULL));
        if (k == INSTANCE_GONE) { /* its handlers are not called any more, and its nodes go when this event is over */
            LNV_CHECK_OK(lnv_ui_register_handler(ui, "onBoxDrop", drop_named_, &r));
            r.kill = inst;
            LNV_CHECK_OK(lnv_node_on(ui, box, LNV_UI_EVENT_DRAG_OVER, 0u, drop_kill_, &r, NULL));
        }
        step_ui_(ui, 640.0f, 480.0f, t);
        drop_pointer_(ui, LNV_EVENT_POINTER_DOWN, 10.0f, 10.0f, &t);
        drop_pointer_(ui, LNV_EVENT_POINTER_MOVE, 50.0f, 100.0f, &t);
        LNV_CHECK_EQ_U64(r.starts, 1u);
        drop_pointer_(ui, LNV_EVENT_POINTER_MOVE, 110.0f, 10.0f, &t);
        drop_pointer_(ui, LNV_EVENT_POINTER_UP, 110.0f, 10.0f, &t);
        if (r.finishes != 1u || r.action != (taken ? LNV_DRAG_ACTION_MOVE : LNV_DRAG_ACTION_NONE) || r.remove_source != taken) {
            lnv_test_failf(__FILE__, __LINE__, "case %d: %u ends, action %u, remove_source %d", k, (unsigned)r.finishes,
                           (unsigned)r.action, r.remove_source);
        }
        LNV_CHECK_EQ_U64(r.named, k == NAMED ? 1u : 0u);
        LNV_CHECK_EQ_U64(r.commands, k == COMMAND ? 1u : 0u);
        LNV_CHECK_EQ_U64(r.handled, k == ANOTHER ? 1u : 0u);
        if (k == NOBODY) { /* the next drop is a new one: somebody is there now */
            LNV_CHECK_OK(lnv_ui_register_handler(ui, "onBoxDrop", drop_named_, &r));
            drop_pointer_(ui, LNV_EVENT_POINTER_DOWN, 10.0f, 10.0f, &t);
            drop_pointer_(ui, LNV_EVENT_POINTER_MOVE, 50.0f, 100.0f, &t);
            drop_pointer_(ui, LNV_EVENT_POINTER_MOVE, 110.0f, 10.0f, &t);
            drop_pointer_(ui, LNV_EVENT_POINTER_UP, 110.0f, 10.0f, &t);
            LNV_CHECK(r.starts == 2u && r.finishes == 2u && r.named == 1u);
            LNV_CHECK(r.action == LNV_DRAG_ACTION_MOVE && r.remove_source);
        }
        if (k != INSTANCE_GONE) lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc);
        if (cmd.id != 0u) lnv_ui_command_destroy(ui, cmd);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

static void test_edge_fade_prop(void)
{
    static const char k_ok[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "  { ScrollView; id = \"sv\"; edgeFade = 24; { Panel; }; };\n"
        "  { ListView; id = \"lv\"; edgeFade = 16.5; };\n"
        "  { TreeView; id = \"tv\"; edgeFade = 12; };\n"
        "  { TableView; id = \"tb\"; edgeFade = 20; };\n"
        "  { TextArea; id = \"ta\"; edgeFade = 8; };\n"
        "}\n";
    static const char k_bad[] =
        "--! lnvl 1\n"
        "{ ScrollView; edgeFade = -4; { Panel; }; }\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL, *bad_doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvLayoutDiagList *diags = NULL;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_ok, strlen(k_ok), NULL, &doc, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    diags = NULL;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    {
        static const float k_want[5] = {24.0f, 16.5f, 12.0f, 20.0f, 8.0f};
        LnvNode ch = lnv_node_first_child(ui, lnv_layout_instance_root(inst));
        int idx = 0;
        while (!lnv_node_is_null(ch)) {
            LNV_REQUIRE(idx < 5);
            LNV_CHECK_NEAR(lnv_node_get_float(ui, ch, LNV_PROP_EDGE_FADE), k_want[idx], 1e-4f);
            ch = lnv_node_next_sibling(ui, ch);
            idx++;
        }
        LNV_CHECK_EQ_INT(idx, 5);
    }
    LNV_CHECK(lnv_layout_load_text(ctx, k_bad, strlen(k_bad), NULL, &bad_doc, &diags) != LNV_OK);
    LNV_CHECK(bad_doc == NULL);
    lnv_layout_diag_list_destroy(diags);
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* KI-1320: Theme.tokens referencing earlier tokens in the same Theme resolves at runtime. */
static void test_ki1320_theme_tokens_earlier_ref(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvTheme *th = NULL;
    LnvValue v;
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Theme;\n"
        "  name = \"SelfRef\";\n"
        "  tokens = {\n"
        "    [\"my.a\"] = \"#112233\";\n"
        "    [\"my.b\"] = theme \"my.a\";\n"
        "    [\"my.c\"] = theme \"my.b\";\n"
        "    [\"my.sh\"] = { { y = 3, color = \"#445566\" } };\n"
        "    [\"my.sh2\"] = theme \"my.sh\";\n"
        "  };\n"
        "  rules = {\n"
        "    [\"Panel\"] = { background = theme \"my.c\"; boxShadow = theme \"my.sh2\"; };\n"
        "  };\n"
        "}\n";
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), NULL, &doc, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_layout_doc_create_theme(doc, NULL, &th));
    if (th != NULL) {
        memset(&v, 0, sizeof(v));
        LNV_CHECK_OK(lnv_theme_token(th, "my.c", &v));
        LNV_CHECK_EQ_INT(v.type, LNV_VALUE_COLOR);
        LNV_CHECK(v.u.color.r == 0x11u && v.u.color.g == 0x22u && v.u.color.b == 0x33u);
        memset(&v, 0, sizeof(v));
        LNV_CHECK_OK(lnv_theme_token(th, "my.sh2", &v));
        LNV_CHECK_EQ_INT(v.type, LNV_VALUE_SHADOWS);
        LNV_CHECK_EQ_U64(v.u.shadows.count, 1u);
        lnv_theme_release(th);
    }
    lnv_layout_doc_release(doc);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* KI-1321: per-instance local_theme resolves component params (including Color->Brush and deferred Enum). */
static void test_ki1321_inline_style_param(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvNode root, c1, c2, t1, t2;
    LnvValue v;
    MemFsFile_ files[1];
    MemFsCtx_ mctx;
    LnvFileSystem mfs;
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Card\";\n"
        "    params = {\n"
        "      bg = { type = \"Color\", default = \"#112233\" },\n"
        "      align = { type = \"Enum\", default = \"center\" },\n"
        "    };\n"
        "    { Panel; style = style { background = param \"bg\"; };\n"
        "      { Text; text = \"x\"; style = style { textAlign = param \"align\"; }; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://card.lnvl\" };\n"
        "  { Card; bg = \"#aa1122\"; align = \"start\"; };\n"
        "  { Card; bg = \"#22bb33\"; align = \"end\"; };\n"
        "}\n";
    files[0].path = "card.lnvl";
    files[0].data = k_lib;
    files[0].len = strlen(k_lib);
    mctx.files = files;
    mctx.count = 1u;
    mfs = lnv_file_system_init();
    mfs.open_read = memfs_open_;
    mfs.read = memfs_read_;
    mfs.file_size = memfs_size_;
    mfs.close = memfs_close_;
    mfs.user = &mctx;
    ld.fs = &mfs;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), &ld, &doc, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, NULL, &inst) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 0u);
    root = lnv_layout_instance_root(inst);
    c1 = lnv_node_first_child(ui, root);
    c2 = lnv_node_next_sibling(ui, c1);
    t1 = lnv_node_first_child(ui, c1);
    t2 = lnv_node_first_child(ui, c2);
    LNV_REQUIRE(c1.id != 0u && c2.id != 0u && t1.id != 0u && t2.id != 0u);

    LNV_CHECK_OK(lnv_node_get(ui, c1, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_BRUSH);
    LNV_CHECK(v.u.brush.kind == LNV_PAINT_SOLID && v.u.brush.color.r == 0xAAu && v.u.brush.color.g == 0x11u && v.u.brush.color.b == 0x22u);

    LNV_CHECK_OK(lnv_node_get(ui, c2, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_BRUSH);
    LNV_CHECK(v.u.brush.kind == LNV_PAINT_SOLID && v.u.brush.color.r == 0x22u && v.u.brush.color.g == 0xBBu && v.u.brush.color.b == 0x33u);

    LNV_CHECK_OK(lnv_node_get(ui, t1, LNV_PROP_TEXT_ALIGN, &v));
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_ENUM);
    LNV_CHECK_EQ_U64(v.u.bits, (uint64_t)LNV_TEXT_ALIGN_START);

    LNV_CHECK_OK(lnv_node_get(ui, t2, LNV_PROP_TEXT_ALIGN, &v));
    LNV_CHECK_EQ_INT(v.type, LNV_VALUE_ENUM);
    LNV_CHECK_EQ_U64(v.u.bits, (uint64_t)LNV_TEXT_ALIGN_END);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* KI-1309: deferred params (Enum / theme Shadows) work in initial Repeat, Slot expansion, and bind fallback. */
static void test_ki1309_deferred_params_in_repeat_slot_fallback(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvStore *store = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvLayoutInstantiateDesc id = lnv_layout_instantiate_desc_default();
    LnvNode root, rep_t0, rep_t1, slot_t, fb_t;
    LnvValue v;
    MemFsFile_ files[1];
    MemFsCtx_ mctx;
    LnvFileSystem mfs;
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Box\";\n"
        "    { Panel; { Slot; }; };\n"
        "  };\n"
        "  { Component; name = \"Holder\";\n"
        "    params = { align = { type = \"Enum\", default = \"center\" } };\n"
        "    { Column;\n"
        "      { Repeat; items = bind \"rows\"; key = \"id\";\n"
        "        { Text; text = bind \"item.name\"; textAlign = param \"align\"; };\n"
        "      };\n"
        "      { Box;\n"
        "        { Text; id = \"slotTxt\"; text = \"s\"; textAlign = param \"align\"; };\n"
        "      };\n"
        "      { Text; id = \"fbTxt\"; text = \"f\"; textAlign = bind { \"no.such\", fallback = param \"align\" }; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { Holder; align = \"end\"; };\n"
        "}\n";
    files[0].path = "lib.lnvl";
    files[0].data = k_lib;
    files[0].len = strlen(k_lib);
    mctx.files = files;
    mctx.count = 1u;
    mfs = lnv_file_system_init();
    mfs.open_read = memfs_open_;
    mfs.read = memfs_read_;
    mfs.file_size = memfs_size_;
    mfs.close = memfs_close_;
    mfs.user = &mctx;
    ld.fs = &mfs;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    v = mk_i32_(2); LNV_CHECK_OK(lnv_store_set(store, "rows.count", &v));
    v = mk_str_("r0"); LNV_CHECK_OK(lnv_store_set(store, "rows[0].id", &v));
    v = mk_str_("A");  LNV_CHECK_OK(lnv_store_set(store, "rows[0].name", &v));
    v = mk_str_("r1"); LNV_CHECK_OK(lnv_store_set(store, "rows[1].id", &v));
    v = mk_str_("B");  LNV_CHECK_OK(lnv_store_set(store, "rows[1].name", &v));

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), &ld, &doc, NULL) == LNV_OK);
    id.model = lnv_store_model(store);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &id, &inst) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 0u);

    root = lnv_node_first_child(ui, lnv_layout_instance_root(inst)); /* Holder's Column */
    rep_t0 = lnv_node_first_child(ui, root);
    rep_t1 = lnv_node_next_sibling(ui, rep_t0);
    slot_t = lnv_ui_find(ui, root, "slotTxt");
    fb_t = lnv_ui_find(ui, root, "fbTxt");
    LNV_REQUIRE(rep_t0.id != 0u && rep_t1.id != 0u && slot_t.id != 0u && fb_t.id != 0u);

    LNV_CHECK_OK(lnv_node_get(ui, rep_t0, LNV_PROP_TEXT_ALIGN, &v));
    LNV_CHECK_EQ_U64(v.u.bits, (uint64_t)LNV_TEXT_ALIGN_END);
    LNV_CHECK_OK(lnv_node_get(ui, rep_t1, LNV_PROP_TEXT_ALIGN, &v));
    LNV_CHECK_EQ_U64(v.u.bits, (uint64_t)LNV_TEXT_ALIGN_END);
    LNV_CHECK_OK(lnv_node_get(ui, slot_t, LNV_PROP_TEXT_ALIGN, &v));
    LNV_CHECK_EQ_U64(v.u.bits, (uint64_t)LNV_TEXT_ALIGN_END);
    LNV_CHECK_OK(lnv_node_get(ui, fb_t, LNV_PROP_TEXT_ALIGN, &v));
    LNV_CHECK_EQ_U64(v.u.bits, (uint64_t)LNV_TEXT_ALIGN_END);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    lnv_store_destroy(store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* KI-1310: multi-level forwarded default & named Slots preserve caller scope (including across when). */
static void test_ki1310_forwarded_slots_and_named_slots(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvStore *store = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvLayoutInstantiateDesc id = lnv_layout_instantiate_desc_default();
    LnvNode hdr_box, body_box, ftr_box, hdr_t, body_t, ftr_t;
    LnvValue v;
    MemFsFile_ files[1];
    MemFsCtx_ mctx;
    LnvFileSystem mfs;
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Inner\";\n"
        "    params = { tag = { type = \"String\", default = \"WRONG_INNER\" } };\n"
        "    { Column;\n"
        "      { Panel; id = \"hdrBox\"; { Slot; name = \"header\"; }; };\n"
        "      { Column; id = \"bodyBox\"; { Slot; }; };\n"
        "      { Column; id = \"ftrBox\"; when = bind \"showFooter\"; { Slot; name = \"footer\"; }; };\n"
        "    };\n"
        "  };\n"
        "  { Component; name = \"Mid\";\n"
        "    params = { tag = { type = \"String\", default = \"WRONG_MID\" } };\n"
        "    { Inner; tag = \"WRONG_MID\";\n"
        "      { Slot; name = \"header\"; };\n"
        "      { Slot; };\n"
        "      { Slot; name = \"footer\"; };\n"
        "    };\n"
        "  };\n"
        "  { Component; name = \"Outer\";\n"
        "    params = { tag = { type = \"String\", default = \"WRONG_OUTER\" } };\n"
        "    { Mid; tag = \"WRONG_OUTER\";\n"
        "      { Slot; name = \"header\"; };\n"
        "      { Slot; };\n"
        "      { Slot; name = \"footer\"; };\n"
        "    };\n"
        "  };\n"
        "  { Component; name = \"Host\";\n"
        "    params = { tag = { type = \"String\", default = \"OK\" }, align = { type = \"Enum\", default = \"end\" } };\n"
        "    { Outer; tag = \"WRONG_CALL\";\n"
        "      { Text; slot = \"header\"; id = \"hdrT\"; text = param \"tag\"; textAlign = param \"align\"; };\n"
        "      { Text; id = \"bodyT\"; text = bind \"fmt('B:{0}', param.tag)\"; };\n"
        "      { Text; slot = \"footer\"; id = \"ftrT\"; text = bind \"fmt('F:{0}', param.tag)\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\"; uses = { \"res://slots.lnvl\" };\n"
        "  { Host; tag = \"CALLER\"; align = \"center\"; };\n"
        "}\n";
    files[0].path = "slots.lnvl";
    files[0].data = k_lib;
    files[0].len = strlen(k_lib);
    mctx.files = files;
    mctx.count = 1u;
    mfs = lnv_file_system_init();
    mfs.open_read = memfs_open_;
    mfs.read = memfs_read_;
    mfs.file_size = memfs_size_;
    mfs.close = memfs_close_;
    mfs.user = &mctx;
    ld.fs = &mfs;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    v = mk_bool_(false); LNV_CHECK_OK(lnv_store_set(store, "showFooter", &v));

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), &ld, &doc, NULL) == LNV_OK);
    id.model = lnv_store_model(store);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &id, &inst) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 0u);

    hdr_box = lnv_ui_find(ui, (LnvNode){0}, "root/hdrBox");
    body_box = lnv_ui_find(ui, (LnvNode){0}, "root/bodyBox");
    LNV_REQUIRE(hdr_box.id != 0u && body_box.id != 0u);

    hdr_t = lnv_node_first_child(ui, hdr_box);
    body_t = lnv_node_first_child(ui, body_box);
    LNV_REQUIRE(hdr_t.id != 0u && body_t.id != 0u);
    LNV_CHECK(lnv_node_next_sibling(ui, hdr_t).id == 0u);
    LNV_CHECK(lnv_node_next_sibling(ui, body_t).id == 0u);

    LNV_CHECK_OK(lnv_node_get(ui, hdr_t, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 6u && memcmp(v.u.str.ptr, "CALLER", 6u) == 0);
    LNV_CHECK_OK(lnv_node_get(ui, hdr_t, LNV_PROP_TEXT_ALIGN, &v));
    LNV_CHECK_EQ_U64(v.u.bits, (uint64_t)LNV_TEXT_ALIGN_CENTER);

    LNV_CHECK_OK(lnv_node_get(ui, body_t, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 8u && memcmp(v.u.str.ptr, "B:CALLER", 8u) == 0);

    /* Activate the gated named slot lazily and verify caller scope survived 3 levels. */
    LNV_CHECK(lnv_ui_find(ui, (LnvNode){0}, "root/ftrBox").id == 0u);
    v = mk_bool_(true); LNV_CHECK_OK(lnv_store_set(store, "showFooter", &v));
    step_ui_(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    ftr_box = lnv_ui_find(ui, (LnvNode){0}, "root/ftrBox");
    LNV_REQUIRE(ftr_box.id != 0u);
    ftr_t = lnv_node_first_child(ui, ftr_box);
    LNV_REQUIRE(ftr_t.id != 0u);
    LNV_CHECK_OK(lnv_node_get(ui, ftr_t, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 8u && memcmp(v.u.str.ptr, "F:CALLER", 8u) == 0);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    lnv_store_destroy(store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* KI-1314 (part 1): hot reload always re-evaluates theme "..." properties even when token spelling is unchanged. */
static void test_ki1314_hot_reload_theme_token(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvTheme *th1 = NULL, *th2 = NULL;
    LnvLayoutDoc *doc1 = NULL, *doc2 = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvNode root;
    LnvValue v;
    static const char k_th1[] =
        "--! lnvl 1\n{ Theme; name = \"T1\"; base = \"dark\"; tokens = { [\"color.accent\"] = \"#aa0000\"; }; }\n";
    static const char k_th2[] =
        "--! lnvl 1\n{ Theme; name = \"T2\"; base = \"dark\"; tokens = { [\"color.accent\"] = \"#00bb00\"; }; }\n";
    static const char k_ui1[] =
        "--! lnvl 1\n{ Panel; id = \"p\"; background = theme \"color.accent\"; opacity = 0.5; }\n";
    static const char k_ui2[] =
        "--! lnvl 1\n{ Panel; id = \"p\"; background = theme \"color.accent\"; opacity = 0.5; }\n";
    LnvLayoutDoc *tdoc1 = NULL, *tdoc2 = NULL;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_th1, strlen(k_th1), NULL, &tdoc1, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_layout_doc_create_theme(tdoc1, NULL, &th1) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_th2, strlen(k_th2), NULL, &tdoc2, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_layout_doc_create_theme(tdoc2, NULL, &th2) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(ui, th1));

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_ui1, strlen(k_ui1), NULL, &doc1, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc1, NULL, &inst) == LNV_OK);
    root = lnv_layout_instance_root(inst);
    LNV_CHECK_OK(lnv_node_get(ui, root, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK(v.type == LNV_VALUE_BRUSH && v.u.brush.color.r == 0xAAu && v.u.brush.color.g == 0u);

    /* Change theme and hot-reload with same token name: background MUST update to #00bb00. */
    LNV_CHECK_OK(lnv_ui_set_theme(ui, th2));
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_ui2, strlen(k_ui2), NULL, &doc2, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_layout_apply_patch(inst, doc2, NULL));
    LNV_CHECK_OK(lnv_node_get(ui, root, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK(v.type == LNV_VALUE_BRUSH && v.u.brush.color.r == 0u && v.u.brush.color.g == 0xBBu);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc2);
    lnv_layout_doc_release(doc1);
    lnv_layout_doc_release(tdoc2);
    lnv_layout_doc_release(tdoc1);
    lnv_theme_release(th2);
    lnv_theme_release(th1);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct Ki1315TrCtx_ {
    LnvLayoutInstance *inst;
    LnvResult          ret_on_first;
    bool               destroy_on_first;
    uint32_t           calls;
} Ki1315TrCtx_;

static LnvResult ki1315_resolve_tr_(void *user, const char *key, const LnvValue *args, uint32_t arg_count,
                                    LnvStrBuf *out_utf8)
{
    Ki1315TrCtx_ *tc = (Ki1315TrCtx_ *)user;
    (void)args;
    (void)arg_count;
    tc->calls++;
    if (tc->destroy_on_first && tc->inst != NULL && strcmp(key, "boom") == 0) {
        lnv_layout_instance_destroy(tc->inst);
    }
    if (tc->ret_on_first != LNV_OK) {
        return tc->ret_on_first;
    }
    return lnv_strbuf_append_cstr(out_utf8, key);
}

/* KI-1315: comp_eval_params_ propagates OOM/errors and checks instance destruction after callbacks. */
static void test_ki1315_comp_eval_params_error_and_destroy(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *store = NULL;
    LnvLayoutDoc *doc_oom = NULL, *doc_des = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    Ki1315TrCtx_ tc;
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Card\";\n"
        "    params = { a = { type = \"String\", default = \"da\" }, b = { type = \"String\", default = \"db\" } };\n"
        "    { Column; { Text; id = \"ta\"; text = param \"a\"; }; { Text; id = \"tb\"; text = param \"b\"; }; }; };\n"
        "}\n";
    static const char k_oom_ui[] =
        "--! lnvl 1\n"
        "{ Panel; uses = { \"res://ki1315_lib.lnvl\" }; { Card; a = tr(\"first\"); b = tr(\"second\"); }; }\n";
    static const char k_des_ui[] =
        "--! lnvl 1\n"
        "{ Panel; uses = { \"res://ki1315_lib.lnvl\" };\n"
        "  { Card; when = bind \"show\"; a = tr(\"boom\"); b = tr(\"after\"); }; }\n";
    MemFsFile_ files[1];
    MemFsCtx_ fs_ctx;
    LnvFileSystem fs;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    v = lnv_value_bool(false);
    LNV_REQUIRE(lnv_store_set(store, "show", &v) == LNV_OK);

    files[0].path = "ki1315_lib.lnvl";
    files[0].data = k_lib;
    files[0].len = strlen(k_lib);
    fs_ctx.files = files;
    fs_ctx.count = 1u;
    fs = lnv_file_system_init();
    fs.open_read = memfs_open_;
    fs.read = memfs_read_;
    fs.file_size = memfs_size_;
    fs.close = memfs_close_;
    fs.user = &fs_ctx;
    ld.fs = &fs;
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_oom_ui, strlen(k_oom_ui), &ld, &doc_oom, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_des_ui, strlen(k_des_ui), &ld, &doc_des, NULL) == LNV_OK);

    /* Case 1: resolve_tr returns LNV_ERR_OUT_OF_MEMORY during comp_eval_params_ -> instantiate must fail with OOM. */
    memset(&tc, 0, sizeof(tc));
    tc.ret_on_first = LNV_ERR_OUT_OF_MEMORY;
    hooks.user = &tc;
    hooks.resolve_tr = ki1315_resolve_tr_;
    idesc.hooks = &hooks;
    LNV_CHECK_EQ_INT(lnv_layout_instantiate(ui, doc_oom, &idesc, &inst), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK(inst == NULL);
    LNV_CHECK_EQ_U64(tc.calls, 1u);

    /* Case 2: resolve_tr destroys inst during comp_eval_params_ -> must stop before evaluating param b. */
    memset(&tc, 0, sizeof(tc));
    tc.ret_on_first = LNV_OK;
    tc.destroy_on_first = true;
    idesc.model = lnv_store_model(store);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc_des, &idesc, &inst) == LNV_OK);
    tc.inst = inst;
    v = lnv_value_bool(true);
    LNV_CHECK_OK(lnv_store_set(store, "show", &v));
    /* Must NOT have evaluated the second param ("after") after instance was destroyed in param a ("boom"). */
    LNV_CHECK_EQ_U64(tc.calls, 1u);

    lnv_layout_doc_release(doc_des);
    lnv_layout_doc_release(doc_oom);
    lnv_ui_destroy(ui);
    lnv_store_destroy(store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct Ki1316ProbeCtx_ {
    LnvContext       *ctx;
    LnvLayoutDoc     *doc_when_false;
    LnvLayoutDoc     *doc_panel;
    bool              ran;
    LnvResult         r_when;
    LnvResult         r_panel;
    LnvLayoutInstance *inst_when;
    LnvLayoutInstance *inst_panel;
    uint64_t          live_before;
    uint64_t          live_after;
} Ki1316ProbeCtx_;

static Ki1316ProbeCtx_ *g_ki1316_probe_ = NULL;

static LnvMeasureResult ki1316_probe_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvMeasureResult m;
    (void)constraints;
    memset(&m, 0, sizeof(m));
    if (g_ki1316_probe_ != NULL && !g_ki1316_probe_->ran) {
        g_ki1316_probe_->ran = true;
        g_ki1316_probe_->r_when = lnv_layout_instantiate(self->ui, g_ki1316_probe_->doc_when_false, NULL,
                                                         &g_ki1316_probe_->inst_when);
        g_ki1316_probe_->live_before = lnv_context_live_objects(g_ki1316_probe_->ctx);
        g_ki1316_probe_->r_panel = lnv_layout_instantiate(self->ui, g_ki1316_probe_->doc_panel, NULL,
                                                          &g_ki1316_probe_->inst_panel);
        g_ki1316_probe_->live_after = lnv_context_live_objects(g_ki1316_probe_->ctx);
    }
    return m;
}

/* KI-1316: lnv_layout_instantiate rejects read-only UI phase at entry without registering or deferring anything. */
static void test_ki1316_instantiate_read_only_precondition(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc_when = NULL, *doc_panel = NULL;
    LnvWidgetClassDesc wcd;
    LnvWidgetCallbacks wcb;
    LnvWidgetClassId wcls = 0u;
    LnvNode probe = {0u};
    Ki1316ProbeCtx_ pc;
    static const char k_when_false[] = "--! lnvl 1\n{ Panel; when = false; }\n";
    static const char k_panel[] = "--! lnvl 1\n{ Panel; }\n";

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_when_false, strlen(k_when_false), NULL, &doc_when, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_panel, strlen(k_panel), NULL, &doc_panel, NULL) == LNV_OK);

    memset(&wcd, 0, sizeof(wcd));
    memset(&wcb, 0, sizeof(wcb));
    wcb.size = (uint32_t)sizeof(wcb);
    wcb.measure = ki1316_probe_measure_;
    wcd.size = (uint32_t)sizeof(wcd);
    wcd.name = "Ki1316Probe";
    wcd.callbacks = &wcb;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wcd, &wcls) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, wcls, &probe) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), probe) == LNV_OK);

    memset(&pc, 0, sizeof(pc));
    pc.ctx = ctx;
    pc.doc_when_false = doc_when;
    pc.doc_panel = doc_panel;
    g_ki1316_probe_ = &pc;
    step_ui_(ui, 200.0f, 100.0f, 0u);
    g_ki1316_probe_ = NULL;

    LNV_CHECK(pc.ran);
    LNV_CHECK_EQ_INT(pc.r_when, LNV_ERR_PRECONDITION);
    LNV_CHECK(pc.inst_when == NULL);
    LNV_CHECK_EQ_INT(pc.r_panel, LNV_ERR_PRECONDITION);
    LNV_CHECK(pc.inst_panel == NULL);
    /* Must NOT have created/deferred an instance into ui->late or retained doc_panel. */
    LNV_CHECK_EQ_U64(pc.live_after, pc.live_before);

    if (pc.inst_when != NULL) lnv_layout_instance_destroy(pc.inst_when);
    if (pc.inst_panel != NULL) lnv_layout_instance_destroy(pc.inst_panel);
    lnv_layout_doc_release(doc_panel);
    lnv_layout_doc_release(doc_when);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct Ki1311CountModel_ {
    LnvModel     base;
    LnvModelVtbl vtbl;
    LnvModel    *inner;
    uint32_t     subs_x;
    uint32_t     subs_y;
    uint64_t     tok_paths[64]; /* 1 = x, 2 = y */
} Ki1311CountModel_;

static LnvResult ki1311_cm_get_(LnvModel *m, const char *path, LnvValue *out)
{
    Ki1311CountModel_ *cm = (Ki1311CountModel_ *)m;
    return cm->inner->vtbl->get(cm->inner, path, out);
}

static LnvResult ki1311_cm_sub_(LnvModel *m, const char *path, LnvModelChangedFn cb, void *user, uint64_t *tok)
{
    Ki1311CountModel_ *cm = (Ki1311CountModel_ *)m;
    LnvResult r = cm->inner->vtbl->subscribe(cm->inner, path, cb, user, tok);
    if (r == LNV_OK && tok != NULL) {
        uint64_t id = *tok;
        if (id < 64u) {
            if (strcmp(path, "x") == 0) { cm->tok_paths[id] = 1u; cm->subs_x++; }
            else if (strcmp(path, "y") == 0) { cm->tok_paths[id] = 2u; cm->subs_y++; }
        }
    }
    return r;
}

static void ki1311_cm_unsub_(LnvModel *m, uint64_t tok)
{
    Ki1311CountModel_ *cm = (Ki1311CountModel_ *)m;
    if (tok < 64u) {
        if (cm->tok_paths[tok] == 1u && cm->subs_x > 0u) cm->subs_x--;
        else if (cm->tok_paths[tok] == 2u && cm->subs_y > 0u) cm->subs_y--;
        cm->tok_paths[tok] = 0u;
    }
    cm->inner->vtbl->unsubscribe(cm->inner, tok);
}

typedef struct Ki1311DiagCtx_ {
    uint32_t count;
} Ki1311DiagCtx_;

static void ki1311_eval_err_(void *user, LnvNode node, LnvPropId prop, LnvResult err, const char *msg)
{
    Ki1311DiagCtx_ *dc = (Ki1311DiagCtx_ *)user;
    (void)node;
    (void)prop;
    (void)err;
    (void)msg;
    dc->count++;
}

static LnvResult ki1311_tr_impl_(const char *prefix, const char *key, const LnvValue *args, uint32_t arg_count,
                                 LnvStrBuf *out)
{
    LnvResult r = lnv_strbuf_append_cstr(out, prefix);
    if (r != LNV_OK) return r;
    r = lnv_strbuf_append_cstr(out, key);
    if (r != LNV_OK) return r;
    if (arg_count > 0u && args[0].type == LNV_VALUE_STRING && args[0].u.str.ptr != NULL) {
        r = lnv_strbuf_append_cstr(out, ":");
        if (r != LNV_OK) return r;
        r = lnv_strbuf_append(out, lnv_str_make(args[0].u.str.ptr, args[0].u.str.len));
    }
    return r;
}

static LnvResult ki1311_tr_(void *user, const char *key, const LnvValue *args, uint32_t arg_count, LnvStrBuf *out)
{
    const char *const *prefix = (const char *const *)user;
    return ki1311_tr_impl_(*prefix, key, args, arg_count, out);
}

/* KI-1311: mid-patch failure keeps node name consistent with content, leaves no ui_bind_sub==0 slot
 * in in->first_bind, keeps subsequent retranslate error-free, and allows retrying the same patch. */
static void test_ki1311_apply_patch_failure_hygiene_and_retry(void)
{
    static const char k_name_old[] =
        "--! lnvl 1\n{ Panel; id = \"oldName\"; opacity = 0.5; }\n";
    static const char k_name_new[] =
        "--! lnvl 1\n{ Panel; id = \"newName\"; class = { \"c1\", \"c2\", \"c3\" }; opacity = 0.8; }\n";
    static const char k_bind_old[] =
        "--! lnvl 1\n{ Text; id = \"t\"; text = tr(\"k1\"); }\n";
    static const char k_bind_new[] =
        "--! lnvl 1\n{ Text; id = \"t\"; text = tr(\"k1\", bind \"x\"); accessibleName = tr(\"k2\", bind \"y\"); }\n";
    int64_t at;
    uint32_t saw_name_fail = 0u;
    uint32_t saw_bind_fail = 0u;

    /* Part 1: sweep OOM points across add_class/set_name/set_prop; name must match content and retry must succeed. */
    for (at = 0; at < 60; ++at) {
        TestAllocCtx_ ta;
        LnvAllocator al;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvLayoutDoc *d1 = NULL, *d2 = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvNode root;
        LnvValue v;
        LnvResult r;

        ta_init_(&ta, &al);
        cd.allocator = &al;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_layout_load_text(ctx, k_name_old, strlen(k_name_old), NULL, &d1, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_layout_load_text(ctx, k_name_new, strlen(k_name_new), NULL, &d2, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_layout_instantiate(ui, d1, NULL, &inst) == LNV_OK);
        root = lnv_layout_instance_root(inst);

        ta.fail_after = at;
        ta.only_once = false;
        r = lnv_layout_apply_patch(inst, d2, NULL);
        ta.fail_after = -1;

        if (r != LNV_OK) {
            const char *nm = lnv_node_name(ui, root);
            saw_name_fail++;
            LNV_CHECK_OK(lnv_node_get(ui, root, LNV_PROP_OPACITY, &v));
            /* If content is still old (0.5), node name must NOT have prematurely switched to "newName". */
            if (v.type == LNV_VALUE_FLOAT && v.u.f < 0.6f) {
                LNV_CHECK(nm != NULL && strcmp(nm, "oldName") == 0);
            }
            LNV_CHECK_OK(lnv_layout_apply_patch(inst, d2, NULL));
        }
        LNV_CHECK(lnv_node_name(ui, root) != NULL && strcmp(lnv_node_name(ui, root), "newName") == 0);
        LNV_CHECK_OK(lnv_node_get(ui, root, LNV_PROP_OPACITY, &v));
        LNV_CHECK(v.type == LNV_VALUE_FLOAT && v.u.f > 0.7f);

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(d2);
        lnv_layout_doc_release(d1);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        if (r == LNV_OK && !ta.failed_once) break;
    }
    LNV_CHECK(saw_name_fail > 0u);

    /* Part 2: sweep OOM points across lnv_node_bind; retranslate after failure must emit 0 errors and retry succeeds. */
    for (at = 0; at < 100; ++at) {
        TestAllocCtx_ ta;
        LnvAllocator al;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvStore *store = NULL;
        LnvLayoutDoc *d1 = NULL, *d2 = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        Ki1311CountModel_ cm;
        Ki1311DiagCtx_ dc = { 0u };
        LnvNode root;
        LnvValue v;
        LnvResult r;

        ta_init_(&ta, &al);
        cd.allocator = &al;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
        v = lnv_value_string("vx", 2u); LNV_REQUIRE(lnv_store_set(store, "x", &v) == LNV_OK);
        v = lnv_value_string("vy", 2u); LNV_REQUIRE(lnv_store_set(store, "y", &v) == LNV_OK);
        LNV_REQUIRE(lnv_layout_load_text(ctx, k_bind_old, strlen(k_bind_old), NULL, &d1, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_layout_load_text(ctx, k_bind_new, strlen(k_bind_new), NULL, &d2, NULL) == LNV_OK);

        memset(&cm, 0, sizeof(cm));
        cm.vtbl.size = (uint32_t)sizeof(cm.vtbl);
        cm.vtbl.get = ki1311_cm_get_;
        cm.vtbl.subscribe = ki1311_cm_sub_;
        cm.vtbl.unsubscribe = ki1311_cm_unsub_;
        cm.base.vtbl = &cm.vtbl;
        cm.inner = lnv_store_model(store);

        const char *tr_pref = "en:";
        hooks.resolve_tr = ki1311_tr_;
        hooks.user = &tr_pref;
        idesc.model = &cm.base;
        idesc.hooks = &hooks;
        idesc.on_eval_error = ki1311_eval_err_;
        idesc.user = &dc;
        LNV_REQUIRE(lnv_layout_instantiate(ui, d1, &idesc, &inst) == LNV_OK);
        root = lnv_layout_instance_root(inst);

        ta.fail_after = at;
        ta.only_once = false;
        r = lnv_layout_apply_patch(inst, d2, NULL);
        ta.fail_after = -1;

        if (r != LNV_OK) {
            bool text_bound = (lnv_node_value_source(ui, root, LNV_PROP_TEXT) == LNV_SOURCE_BINDING);
            bool acc_bound = (lnv_node_value_source(ui, root, LNV_PROP_ACCESSIBLE_NAME) == LNV_SOURCE_BINDING);
            saw_bind_fail++;
            /* No half-initialized slot (ui_bind_sub == 0) may remain subscribed to the model. */
            LNV_CHECK_EQ_U64(cm.subs_x, text_bound ? 1u : 0u);
            LNV_CHECK_EQ_U64(cm.subs_y, acc_bound ? 1u : 0u);
            /* Subsequent retranslate must succeed cleanly with zero eval errors. */
            LNV_CHECK_OK(lnv_layout_instance_retranslate(inst));
            LNV_CHECK_EQ_U64(dc.count, 0u);
            /* Retrying the exact same patch must converge cleanly. */
            LNV_CHECK_OK(lnv_layout_apply_patch(inst, d2, NULL));
        }
        LNV_CHECK_OK(lnv_node_get(ui, root, LNV_PROP_TEXT, &v));
        LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 8u && memcmp(v.u.str.ptr, "en:k1:vx", 8u) == 0);
        LNV_CHECK_OK(lnv_node_get(ui, root, LNV_PROP_ACCESSIBLE_NAME, &v));
        LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 8u && memcmp(v.u.str.ptr, "en:k2:vy", 8u) == 0);

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(d2);
        lnv_layout_doc_release(d1);
        lnv_store_destroy(store);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        if (r == LNV_OK && !ta.failed_once) break;
    }
    LNV_CHECK(saw_bind_fail > 0u);
}

typedef struct Ki1312PartialModel_ {
    LnvModel     base;
    LnvModelVtbl vtbl;
    LnvStore    *store;
    LnvModel    *inner;
    const char  *fail_sub_path;
    bool         trigger_show_on_a_get;
} Ki1312PartialModel_;

static LnvResult ki1312_pm_get_(LnvModel *m, const char *path, LnvValue *out)
{
    Ki1312PartialModel_ *pm = (Ki1312PartialModel_ *)m;
    if (pm->trigger_show_on_a_get && strcmp(path, "a") == 0) {
        LnvValue tv = mk_bool_(true);
        pm->trigger_show_on_a_get = false;
        (void)lnv_store_set(pm->store, "show", &tv);
    }
    return pm->inner->vtbl->get(pm->inner, path, out);
}

static LnvResult ki1312_pm_sub_(LnvModel *m, const char *path, LnvModelChangedFn cb, void *user, uint64_t *tok)
{
    Ki1312PartialModel_ *pm = (Ki1312PartialModel_ *)m;
    if (pm->fail_sub_path != NULL && strcmp(path, pm->fail_sub_path) == 0) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    return pm->inner->vtbl->subscribe(pm->inner, path, cb, user, tok);
}

static void ki1312_pm_unsub_(LnvModel *m, uint64_t tok)
{
    Ki1312PartialModel_ *pm = (Ki1312PartialModel_ *)m;
    pm->inner->vtbl->unsubscribe(pm->inner, tok);
}

static LnvResult ki1312_tr_(void *user, const char *key, const LnvValue *args, uint32_t arg_count, LnvStrBuf *out)
{
    const char *const *prefix = (const char *const *)user;
    return ki1311_tr_impl_(*prefix, key, args, arg_count, out);
}

/* KI-1312: set_model traverses whole tree on single-node failure, applies fallback on failed slot,
 * drains sync queue even on error, and restores TWO_WAY fallback (with fallback_hash) on NULL. */
static void test_ki1312_set_model_full_traversal_and_null_twoway_fallback(void)
{
    static const char k_twoway[] =
        "--! lnvl 1\n"
        "{ Column; { TextField; id = \"tf\"; text = bind { \"name\", mode = \"twoway\", fallback = tr(\"anon\") }; }; }\n";
    static const char k_multi[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "  { Text; id = \"t1\"; text = bind { \"a\", fallback = \"fa\" }; };\n"
        "  { Text; id = \"t2\"; text = bind { \"b\", fallback = \"fb\" }; };\n"
        "  { Text; id = \"t3\"; text = bind { \"c\", fallback = \"fc\" }; };\n"
        "  { Panel; id = \"p_when\"; when = bind \"show\"; };\n"
        "}\n";
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *s1 = NULL, *s2 = NULL;
    LnvLayoutDoc *d_tw = NULL, *d_multi = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    const char *lang = "en:";
    LnvNode tf, t1, t2, t3;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &s1) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &s2) == LNV_OK);

    /* Part 1: set_model(NULL) restores TWO_WAY fallback and updates fallback_hash for retranslate. */
    v = mk_str_("Alice"); LNV_REQUIRE(lnv_store_set(s1, "name", &v) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_twoway, strlen(k_twoway), NULL, &d_tw, NULL) == LNV_OK);
    hooks.resolve_tr = ki1312_tr_;
    hooks.user = &lang;
    idesc.model = lnv_store_model(s1);
    idesc.hooks = &hooks;
    LNV_REQUIRE(lnv_layout_instantiate(ui, d_tw, &idesc, &inst) == LNV_OK);
    tf = lnv_ui_find(ui, lnv_layout_instance_root(inst), "tf");
    LNV_REQUIRE(tf.id != 0u);
    LNV_CHECK_OK(lnv_node_get(ui, tf, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 5u && memcmp(v.u.str.ptr, "Alice", 5u) == 0);

    LNV_CHECK_OK(lnv_layout_instance_set_model(inst, NULL));
    LNV_CHECK_OK(lnv_node_get(ui, tf, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 7u && memcmp(v.u.str.ptr, "en:anon", 7u) == 0);

    /* Change translation prefix and retranslate: fallback_hash must have been recorded so it updates. */
    lang = "de:";
    LNV_CHECK_OK(lnv_layout_instance_retranslate(inst));
    LNV_CHECK_OK(lnv_node_get(ui, tf, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 7u && memcmp(v.u.str.ptr, "de:anon", 7u) == 0);
    lnv_layout_instance_destroy(inst);
    inst = NULL;

    /* Part 2: 3 bound nodes + when; node 2 subscribe fails -> node 1 & 3 bind to s2, node 2 gets fallback,
     * sync queue drains, and set_model returns the first error. */
    v = mk_str_("a1"); LNV_REQUIRE(lnv_store_set(s1, "a", &v) == LNV_OK);
    v = mk_str_("b1"); LNV_REQUIRE(lnv_store_set(s1, "b", &v) == LNV_OK);
    v = mk_str_("c1"); LNV_REQUIRE(lnv_store_set(s1, "c", &v) == LNV_OK);
    v = mk_bool_(false); LNV_REQUIRE(lnv_store_set(s1, "show", &v) == LNV_OK);

    v = mk_str_("a2"); LNV_REQUIRE(lnv_store_set(s2, "a", &v) == LNV_OK);
    v = mk_str_("b2"); LNV_REQUIRE(lnv_store_set(s2, "b", &v) == LNV_OK);
    v = mk_str_("c2"); LNV_REQUIRE(lnv_store_set(s2, "c", &v) == LNV_OK);
    v = mk_bool_(false); LNV_REQUIRE(lnv_store_set(s2, "show", &v) == LNV_OK);

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_multi, strlen(k_multi), NULL, &d_multi, NULL) == LNV_OK);
    idesc = lnv_layout_instantiate_desc_default();
    idesc.model = lnv_store_model(s1);
    LNV_REQUIRE(lnv_layout_instantiate(ui, d_multi, &idesc, &inst) == LNV_OK);
    t1 = lnv_ui_find(ui, lnv_layout_instance_root(inst), "t1");
    t2 = lnv_ui_find(ui, lnv_layout_instance_root(inst), "t2");
    t3 = lnv_ui_find(ui, lnv_layout_instance_root(inst), "t3");
    LNV_REQUIRE(t1.id != 0u && t2.id != 0u && t3.id != 0u);

    {
        Ki1312PartialModel_ pm;
        memset(&pm, 0, sizeof(pm));
        pm.vtbl.size = (uint32_t)sizeof(pm.vtbl);
        pm.vtbl.get = ki1312_pm_get_;
        pm.vtbl.subscribe = ki1312_pm_sub_;
        pm.vtbl.unsubscribe = ki1312_pm_unsub_;
        pm.base.vtbl = &pm.vtbl;
        pm.store = s2;
        pm.inner = lnv_store_model(s2);
        pm.fail_sub_path = "b";
        pm.trigger_show_on_a_get = true;

        LNV_CHECK_EQ_INT(lnv_layout_instance_set_model(inst, &pm.base), LNV_ERR_OUT_OF_MEMORY);
        step_ui_(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

        LNV_CHECK_OK(lnv_node_get(ui, t1, LNV_PROP_TEXT, &v));
        LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 2u && memcmp(v.u.str.ptr, "a2", 2u) == 0);
        LNV_CHECK_OK(lnv_node_get(ui, t2, LNV_PROP_TEXT, &v));
        LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 2u && memcmp(v.u.str.ptr, "fb", 2u) == 0);
        LNV_CHECK_OK(lnv_node_get(ui, t3, LNV_PROP_TEXT, &v));
        LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 2u && memcmp(v.u.str.ptr, "c2", 2u) == 0);
        LNV_CHECK(lnv_ui_find(ui, lnv_layout_instance_root(inst), "p_when").id != 0u);

        /* Verify t3 is actively subscribed to s2 despite t2's failure. */
        v = mk_str_("c3"); LNV_REQUIRE(lnv_store_set(s2, "c", &v) == LNV_OK);
        step_ui_(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_node_get(ui, t3, LNV_PROP_TEXT, &v));
        LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 2u && memcmp(v.u.str.ptr, "c3", 2u) == 0);
        lnv_layout_instance_destroy(inst);
    }

    lnv_layout_doc_release(d_multi);
    lnv_layout_doc_release(d_tw);
    lnv_store_destroy(s2);
    lnv_store_destroy(s1);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct Ki1317KeyModel_ {
    LnvModel           base;
    LnvModelVtbl       vtbl;
    LnvModel          *inner;
    LnvLayoutInstance *destroy_inst;
    bool               return_null_str_key;
    uint32_t           key_gets;
} Ki1317KeyModel_;

static LnvResult ki1317_km_get_(LnvModel *m, const char *path, LnvValue *out)
{
    Ki1317KeyModel_ *km = (Ki1317KeyModel_ *)m;
    if (strstr(path, ".id") != NULL) {
        km->key_gets++;
        if (km->destroy_inst != NULL) {
            lnv_layout_instance_destroy(km->destroy_inst);
            km->destroy_inst = NULL;
        }
        if (km->return_null_str_key) {
            memset(out, 0, sizeof(*out));
            out->type = LNV_VALUE_STRING;
            out->u.str.ptr = NULL;
            out->u.str.len = 0u;
            return LNV_OK;
        }
    }
    return km->inner->vtbl->get(km->inner, path, out);
}

static LnvResult ki1317_km_sub_(LnvModel *m, const char *path, LnvModelChangedFn cb, void *user, uint64_t *tok)
{
    Ki1317KeyModel_ *km = (Ki1317KeyModel_ *)m;
    return km->inner->vtbl->subscribe(km->inner, path, cb, user, tok);
}

static void ki1317_km_unsub_(LnvModel *m, uint64_t tok)
{
    Ki1317KeyModel_ *km = (Ki1317KeyModel_ *)m;
    km->inner->vtbl->unsubscribe(km->inner, tok);
}

/* KI-1317: Repeat checks instance destroy after get(kpath), treats NULL string key as "",
 * and replaces a single-child container's sole item by building detached first. */
static void test_ki1317_repeat_key_destroy_null_and_single_child(void)
{
    static const char k_single[] =
        "--! lnvl 1\n"
        "{ Panel; id = \"p\";\n"
        "  { Repeat; items = bind \"items\"; key = \"id\";\n"
        "    { Text; text = bind \"item.id\"; };\n"
        "  };\n"
        "}\n";
    static const char k_list[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\";\n"
        "  { Repeat; items = bind \"items\"; key = \"id\";\n"
        "    { Text; text = bind \"item.val\"; };\n"
        "  };\n"
        "}\n";

    /* Part 1: single-child Panel + Repeat key change ("a" -> "b"), plus OOM leaving old child intact. */
    {
        TestAllocCtx_ ta;
        LnvAllocator al;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL, *sctx = NULL;
        LnvUi *ui = NULL;
        LnvStore *store = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        LnvNode p, child;
        LnvValue v;
        int64_t at;

        ta_init_(&ta, &al);
        LNV_REQUIRE(lnv_context_create(&cd, &sctx) == LNV_OK);
        cd.allocator = &al;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_store_create(sctx, NULL, &store) == LNV_OK);
        v = mk_i32_(1); LNV_REQUIRE(lnv_store_set(store, "items.count", &v) == LNV_OK);
        v = mk_str_("a"); LNV_REQUIRE(lnv_store_set(store, "items[0].id", &v) == LNV_OK);

        LNV_REQUIRE(lnv_layout_load_text(ctx, k_single, strlen(k_single), NULL, &doc, NULL) == LNV_OK);
        idesc.model = lnv_store_model(store);
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
        p = lnv_layout_instance_root(inst);
        child = lnv_node_first_child(ui, p);
        LNV_REQUIRE(child.id != 0u);
        LNV_CHECK_OK(lnv_node_get(ui, child, LNV_PROP_TEXT, &v));
        LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 1u && v.u.str.ptr[0] == 'a');

        /* Change the sole item's key from "a" to "b": Panel must replace its child with a new Text "b". */
        {
            LnvNode old_child = child;
            v = mk_str_("b"); LNV_REQUIRE(lnv_store_set(store, "items[0].id", &v) == LNV_OK);
            step_ui_(ui, 200.0f, 100.0f, 16 * LNV_NS_PER_MS);
            child = lnv_node_first_child(ui, p);
            LNV_REQUIRE(child.id != 0u);
            LNV_CHECK(child.id != old_child.id);
            LNV_CHECK(lnv_node_next_sibling(ui, child).id == 0u);
            LNV_CHECK_OK(lnv_node_get(ui, child, LNV_PROP_TEXT, &v));
            LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 1u && v.u.str.ptr[0] == 'b');
        }

        /* Sweep OOM inside repeat_sync_ while trying to replace "b" with "c": old child "b" stays intact. */
        for (at = 0; at < 15; ++at) {
            char key_s[8];
            snprintf(key_s, sizeof(key_s), "c%d", (int)at);
            ta.fail_after = at;
            ta.only_once = false;
            ta.failed_once = false;
            v = mk_str_(key_s); LNV_REQUIRE(lnv_store_set(store, "items[0].id", &v) == LNV_OK);
            ta.fail_after = -1;
            if (ta.failed_once) {
                LNV_CHECK_EQ_U64(lnv_node_first_child(ui, p).id, child.id);
            } else {
                child = lnv_node_first_child(ui, p);
                break;
            }
        }
        LNV_CHECK(lnv_node_first_child(ui, p).id != 0u);

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc);
        lnv_store_destroy(store);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(sctx), 0u);
        lnv_context_destroy(sctx);
    }

    /* Part 2: NULL string pointer key -> treated as "" without UB; destroy in get(kpath) stops immediately. */
    {
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvStore *store = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        Ki1317KeyModel_ km;
        LnvValue v;

        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
        v = mk_i32_(1); LNV_REQUIRE(lnv_store_set(store, "items.count", &v) == LNV_OK);
        v = mk_str_("v0"); LNV_REQUIRE(lnv_store_set(store, "items[0].val", &v) == LNV_OK);
        v = mk_str_("v1"); LNV_REQUIRE(lnv_store_set(store, "items[1].val", &v) == LNV_OK);
        v = mk_str_("v2"); LNV_REQUIRE(lnv_store_set(store, "items[2].val", &v) == LNV_OK);

        memset(&km, 0, sizeof(km));
        km.vtbl.size = (uint32_t)sizeof(km.vtbl);
        km.vtbl.get = ki1317_km_get_;
        km.vtbl.subscribe = ki1317_km_sub_;
        km.vtbl.unsubscribe = ki1317_km_unsub_;
        km.base.vtbl = &km.vtbl;
        km.inner = lnv_store_model(store);
        km.return_null_str_key = true;

        LNV_REQUIRE(lnv_layout_load_text(ctx, k_list, strlen(k_list), NULL, &doc, NULL) == LNV_OK);
        idesc.model = &km.base;
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
        LNV_CHECK_EQ_U64(km.key_gets, 1u);

        /* Trigger repeat_sync_ with 3 items where get("items[0].id") destroys inst -> must stop at 1 get. */
        km.key_gets = 0u;
        km.destroy_inst = inst;
        v = mk_i32_(3); LNV_REQUIRE(lnv_store_set(store, "items.count", &v) == LNV_OK);
        LNV_CHECK_EQ_U64(km.key_gets, 1u);

        lnv_layout_doc_release(doc);
        lnv_store_destroy(store);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

/* KI-1324 (RFC-0044 §2.5): when = param "x" must inspect the parameter value; missing/false is falsy. */
static void test_ki1324_when_param_truthiness(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Gate\";\n"
        "    params = {\n"
        "      show = \"Bool\",\n"
        "      defFalse = { type = \"Bool\", default = false },\n"
        "      defTrue = { type = \"Bool\", default = true }\n"
        "    };\n"
        "    { Column;\n"
        "      { Text; id = \"t_show\"; when = param \"show\"; text = \"S\"; };\n"
        "      { Text; id = \"t_def\"; when = param \"defFalse\"; text = \"D\"; };\n"
        "      { Text; id = \"t_def_t\"; when = param \"defTrue\"; text = \"T\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://g.lnvl\" };\n"
        "  { Gate; id = \"g_false\"; show = false; defTrue = false; };\n"
        "  { Gate; id = \"g_missing\"; };\n"
        "  { Gate; id = \"g_true\"; show = true; defFalse = true; };\n"
        "}\n";
    MemFsFile_ files[1];
    MemFsCtx_ mctx;
    LnvFileSystem mfs;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvNode root;

    files[0].path = "g.lnvl";
    files[0].data = k_lib;
    files[0].len = strlen(k_lib);
    mctx.files = files;
    mctx.count = 1u;
    mfs = lnv_file_system_init();
    mfs.open_read = memfs_open_;
    mfs.read = memfs_read_;
    mfs.file_size = memfs_size_;
    mfs.close = memfs_close_;
    mfs.user = &mctx;
    ld.fs = &mfs;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_ui, strlen(k_ui), &ld, &doc, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, NULL, &inst) == LNV_OK);
    root = lnv_layout_instance_root(inst);

    /* g_false: show=false, defFalse=default(false), defTrue=false -> all three hidden */
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, root, "g_false/t_show")));
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, root, "g_false/t_def")));
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, root, "g_false/t_def_t")));

    /* g_missing: show=missing, defFalse=default(false), defTrue=default(true) -> only t_def_t mounted */
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, root, "g_missing/t_show")));
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, root, "g_missing/t_def")));
    LNV_CHECK(!lnv_node_is_null(lnv_ui_find(ui, root, "g_missing/t_def_t")));

    /* g_true: show=true, defFalse=true, defTrue=default(true) -> all three mounted */
    LNV_CHECK(!lnv_node_is_null(lnv_ui_find(ui, root, "g_true/t_show")));
    LNV_CHECK(!lnv_node_is_null(lnv_ui_find(ui, root, "g_true/t_def")));
    LNV_CHECK(!lnv_node_is_null(lnv_ui_find(ui, root, "g_true/t_def_t")));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* RFC-0044 §3 #3 & §7 #14: all-constant component instantiation must not add allocations. */
static void test_rfc0044_const_param_alloc_count(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"ConstCard\";\n"
        "    params = { title = \"String\", count = { type = \"Int32\", default = 1 } };\n"
        "    { Row;\n"
        "      { Text; id = \"t\"; text = param \"title\"; };\n"
        "      { Text; id = \"c\"; text = bind \"fmt('{0}', param.count)\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://cc.lnvl\" };\n"
        "  { ConstCard; id = \"card\"; title = \"Hello\"; count = 7; };\n"
        "}\n";
    MemFsFile_ files[1];
    MemFsCtx_ mctx;
    LnvFileSystem mfs;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    TestAllocCtx_ ta;
    LnvAllocator al;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    uint64_t a0, r0, a_diff, r_diff;

    files[0].path = "cc.lnvl";
    files[0].data = k_lib;
    files[0].len = strlen(k_lib);
    mctx.files = files;
    mctx.count = 1u;
    mfs = lnv_file_system_init();
    mfs.open_read = memfs_open_;
    mfs.read = memfs_read_;
    mfs.file_size = memfs_size_;
    mfs.close = memfs_close_;
    mfs.user = &mctx;
    ld.fs = &mfs;

    ta_init_(&ta, &al);
    cd.allocator = &al;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_ui, strlen(k_ui), &ld, &doc, NULL) == LNV_OK);

    a0 = ta.alloc_calls;
    r0 = ta.realloc_calls;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, NULL, &inst) == LNV_OK);
    a_diff = ta.alloc_calls - a0;
    r_diff = ta.realloc_calls - r0;
    printf("  [alloc] const-param component instantiate: alloc=%llu realloc=%llu\n",
           (unsigned long long)a_diff, (unsigned long long)r_diff);
    /* Single-block param frame allocation saves 5 allocations vs the 40-alloc pre-RFC-0044 baseline. */
    LNV_CHECK_EQ_U64(a_diff, 35u);
    LNV_CHECK_EQ_U64(r_diff, 0u);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* A row that takes the place of another in a container for one child is made there, not outside of the tree: its colors come
 * from the theme of the subtree, and so does what a style of its own is made of. */
static void test_ki1317_single_child_row_theme(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Panel; id = \"p\";\n"
        "    { Repeat; items = bind \"items\"; key = \"id\";\n"
        "      { Panel; background = theme \"color.accent\"; { Text; text = bind \"item.id\"; }; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_theme[] =
        "--! lnvl 1\n{ Theme; name = \"T\"; base = \"dark\"; tokens = { [\"color.accent\"] = \"#12ab34\"; }; }\n";
    LnvContextDesc cd = lnv_context_desc_default();
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *store = NULL;
    LnvLayoutDoc *doc = NULL, *tdoc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvTheme *th = NULL;
    LnvNode p, row, old;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    v = mk_i32_(1); LNV_REQUIRE(lnv_store_set(store, "items.count", &v) == LNV_OK);
    v = mk_str_("a"); LNV_REQUIRE(lnv_store_set(store, "items[0].id", &v) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_theme, strlen(k_theme), NULL, &tdoc, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_layout_doc_create_theme(tdoc, NULL, &th) == LNV_OK);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), NULL, &doc, NULL) == LNV_OK);
    idesc.model = lnv_store_model(store);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    p = lnv_ui_find(ui, (LnvNode){0}, "root/p");
    LNV_REQUIRE(p.id != 0u);
    LNV_CHECK_OK(lnv_node_set_theme(ui, p, th));

    old = lnv_node_first_child(ui, p);
    v = mk_str_("b"); LNV_REQUIRE(lnv_store_set(store, "items[0].id", &v) == LNV_OK);
    step_ui_(ui, 200.0f, 100.0f, 16 * LNV_NS_PER_MS);
    row = lnv_node_first_child(ui, p);
    LNV_REQUIRE(row.id != 0u);
    LNV_CHECK(row.id != old.id);
    LNV_CHECK(lnv_node_next_sibling(ui, row).id == 0u);
    LNV_CHECK_OK(lnv_node_get(ui, row, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK(v.type == LNV_VALUE_BRUSH && v.u.brush.color.r == 0x12u && v.u.brush.color.g == 0xABu && v.u.brush.color.b == 0x34u);

    /* Two rows do not fit: the one that is there stays. */
    v = mk_str_("c"); LNV_REQUIRE(lnv_store_set(store, "items[1].id", &v) == LNV_OK);
    v = mk_i32_(2); LNV_REQUIRE(lnv_store_set(store, "items.count", &v) == LNV_OK);
    step_ui_(ui, 200.0f, 100.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_node_first_child(ui, p).id, row.id);
    LNV_CHECK(lnv_node_next_sibling(ui, row).id == 0u);
    v = mk_str_("d"); LNV_REQUIRE(lnv_store_set(store, "items[0].id", &v) == LNV_OK);
    step_ui_(ui, 200.0f, 100.0f, 48 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_node_first_child(ui, p).id, row.id);
    v = mk_i32_(1); LNV_REQUIRE(lnv_store_set(store, "items.count", &v) == LNV_OK);
    step_ui_(ui, 200.0f, 100.0f, 64 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_node_first_child(ui, p).id != 0u && lnv_node_first_child(ui, p).id != row.id);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_layout_doc_release(tdoc);
    lnv_ui_destroy(ui);
    lnv_theme_release(th);
    lnv_store_destroy(store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_doc_tabs_lnvl_and_hot_reload(void)
{
    static const char k_v1[] =
        "--! lnvl 1\n"
        "{ TabView;\n"
        "    id = \"docs\";\n"
        "    tabSwitchMode = \"mru\";\n"
        "    selectedIndex = bind { \"sel\", mode = \"twoway\" };\n"
        "    { Panel; id = \"p0\"; [\"TabView.title\"] = \"A\"; [\"TabView.pinned\"] = true; [\"TabView.dirty\"] = bind { \"d0\", mode = \"twoway\" }; };\n"
        "    { Panel; id = \"p1\"; [\"TabView.title\"] = \"B\"; [\"TabView.pinned\"] = false; [\"TabView.dirty\"] = true; };\n"
        "}\n";
    static const char k_v2[] =
        "--! lnvl 1\n"
        "{ TabView;\n"
        "    id = \"docs\";\n"
        "    tabSwitchMode = \"linear\";\n"
        "    selectedIndex = bind { \"sel\", mode = \"twoway\" };\n"
        "    { Panel; id = \"p0\"; [\"TabView.title\"] = \"A\"; [\"TabView.pinned\"] = false; [\"TabView.dirty\"] = bind { \"d0\", mode = \"twoway\" }; };\n"
        "    { Panel; id = \"p1\"; [\"TabView.title\"] = \"B\"; [\"TabView.pinned\"] = true; [\"TabView.dirty\"] = false; };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    TestAllocCtx_ tac;
    LnvAllocator tal;
    LnvStore *store = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc1 = NULL, *doc2 = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvNode tv, p0, p1;
    LnvValue ev_val;

    ta_init_(&tac, &tal);
    cd.allocator = &tal;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
    {
        LnvValue v = mk_i32_(0);
        LNV_CHECK_OK(lnv_store_set(store, "sel", &v));
        v.type = LNV_VALUE_BOOL;
        v.u.b = true;
        LNV_CHECK_OK(lnv_store_set(store, "d0", &v));
    }

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_v1, strlen(k_v1), NULL, &doc1, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_v2, strlen(k_v2), NULL, &doc2, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);

    idesc.model = lnv_store_model(store);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc1, &idesc, &inst) == LNV_OK);
    step_ui_(ui, 420.0f, 240.0f, 16 * LNV_NS_PER_MS);

    tv = lnv_ui_find(ui, (LnvNode){0u}, "docs");
    p0 = lnv_ui_find(ui, tv, "p0");
    p1 = lnv_ui_find(ui, tv, "p1");
    LNV_REQUIRE(tv.id != 0u && p0.id != 0u && p1.id != 0u);
    memset(&ev_val, 0, sizeof(ev_val));
    LNV_CHECK_OK(lnv_node_get(ui, tv, LNV_PROP_TAB_SWITCH_MODE, &ev_val));
    LNV_CHECK(ev_val.type == LNV_VALUE_ENUM && ev_val.u.bits == LNV_PROP_TAB_SWITCH_MODE_MRU);
    LNV_CHECK(lnv_node_get_bool(ui, p0, LNV_PROP_TAB_VIEW_PINNED));
    LNV_CHECK(lnv_node_get_bool(ui, p0, LNV_PROP_TAB_VIEW_DIRTY));
    LNV_CHECK(lnv_node_get_bool(ui, p1, LNV_PROP_TAB_VIEW_DIRTY));

    /* Hot-reload patch flips pinned, dirty, and tabSwitchMode while preserving two-way selectedIndex. */
    LNV_CHECK_OK(lnv_layout_apply_patch(inst, doc2, NULL));
    step_ui_(ui, 420.0f, 240.0f, 32 * LNV_NS_PER_MS);
    memset(&ev_val, 0, sizeof(ev_val));
    LNV_CHECK_OK(lnv_node_get(ui, tv, LNV_PROP_TAB_SWITCH_MODE, &ev_val));
    LNV_CHECK(ev_val.type == LNV_VALUE_ENUM && ev_val.u.bits == LNV_PROP_TAB_SWITCH_MODE_LINEAR);
    LNV_CHECK(!lnv_node_get_bool(ui, p0, LNV_PROP_TAB_VIEW_PINNED));
    LNV_CHECK(lnv_node_get_bool(ui, p1, LNV_PROP_TAB_VIEW_PINNED));
    LNV_CHECK(!lnv_node_get_bool(ui, p1, LNV_PROP_TAB_VIEW_DIRTY));
    {
        LnvValue v = mk_i32_(1);
        LNV_CHECK_OK(lnv_store_set(store, "sel", &v));
        step_ui_(ui, 420.0f, 240.0f, 48 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_INT(lnv_node_get_int(ui, tv, LNV_PROP_SELECTED_INDEX), 1);
    }

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc2);
    lnv_layout_doc_release(doc1);
    lnv_ui_destroy(ui);
    lnv_store_destroy(store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(tac.alloc_calls, tac.free_calls);
}

/* RFC-0046 §10 #6: motion in .lnvl with `when`, keyed `Repeat`, components, and hot reload. */
static void test_motion_when_repeat_comp_hot_reload(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Card\"; params = { label = \"String\" };\n"
        "    { Panel; height = 24; enterMotion = { \"fade\", \"up\" }; exitMotion = \"fade\"; moveMotion = true;\n"
        "      { Text; text = bind \"param.label\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_v1[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\"; uses = { \"res://mcomp.lnvl\" }; motionStagger = \"20ms\";\n"
        "  { Row; height = 20;\n"
        "    { Stack; width = 60; { Panel; id = \"t0\"; width = 40; height = 4; when = bind \"tab == 0\"; motionId = \"tab-line\"; }; };\n"
        "    { Stack; width = 60; { Panel; id = \"t1\"; width = 40; height = 4; when = bind \"tab == 1\"; motionId = \"tab-line\"; }; };\n"
        "  };\n"
        "  { Column; id = \"list\";\n"
        "    { Repeat; items = bind \"items\"; key = \"id\";\n"
        "      { Card; label = bind \"item.name\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_v2[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\"; uses = { \"res://mcomp.lnvl\" }; motionStagger = \"30ms\";\n"
        "  { Row; height = 20;\n"
        "    { Stack; width = 60; { Panel; id = \"t0\"; width = 50; height = 4; when = bind \"tab == 0\"; motionId = \"tab-line\"; }; };\n"
        "    { Stack; width = 60; { Panel; id = \"t1\"; width = 50; height = 4; when = bind \"tab == 1\"; motionId = \"tab-line\"; }; };\n"
        "  };\n"
        "  { Column; id = \"list\";\n"
        "    { Repeat; items = bind \"items\"; key = \"id\";\n"
        "      { Card; label = bind \"item.name\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    MemFsFile_ files[1];
    MemFsCtx_ mctx;
    LnvFileSystem mfs;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *d1 = NULL, *d2 = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvValue v;
    LnvNode list;

    files[0].path = "mcomp.lnvl"; files[0].data = k_lib; files[0].len = strlen(k_lib);
    mctx.files = files; mctx.count = 1u;
    mfs = lnv_file_system_init();
    mfs.open_read = memfs_open_; mfs.read = memfs_read_; mfs.file_size = memfs_size_; mfs.close = memfs_close_;
    mfs.user = &mctx;
    ld.fs = &mfs;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_enable_motion(ui));
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);

    v = mk_i32_(0); LNV_CHECK_OK(lnv_store_set(st, "tab", &v));
    v = mk_i32_(2); LNV_CHECK_OK(lnv_store_set(st, "items.count", &v));
    v = mk_str_("a"); LNV_CHECK_OK(lnv_store_set(st, "items[0].id", &v));
    v = mk_str_("Alpha"); LNV_CHECK_OK(lnv_store_set(st, "items[0].name", &v));
    v = mk_str_("b"); LNV_CHECK_OK(lnv_store_set(st, "items[1].id", &v));
    v = mk_str_("Beta"); LNV_CHECK_OK(lnv_store_set(st, "items[1].name", &v));

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_v1, strlen(k_v1), &ld, &d1, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_v2, strlen(k_v2), &ld, &d2, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);

    idesc.model = lnv_store_model(st);
    LNV_REQUIRE(lnv_layout_instantiate(ui, d1, &idesc, &inst) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    /* First frame with parent also new -> no enter motion yet. */
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    /* 1. Switch tab 0 -> 1 via `when`: triggers `motionId = "tab-line"` fly! */
    v = mk_i32_(1); LNV_CHECK_OK(lnv_store_set(st, "tab", &v));
    step_ui_(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    step_ui_(ui, 400.0f, 300.0f, 2000 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    /* 2. Keyed Repeat add + reorder + remove: triggers enter, move, and exit motions! */
    v = mk_str_("c"); LNV_CHECK_OK(lnv_store_set(st, "items[2].id", &v));
    v = mk_str_("Gamma"); LNV_CHECK_OK(lnv_store_set(st, "items[2].name", &v));
    v = mk_i32_(3); LNV_CHECK_OK(lnv_store_set(st, "items.count", &v));
    step_ui_(ui, 400.0f, 300.0f, 2016 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    list = lnv_ui_find(ui, lnv_ui_root(ui), "list");
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, list), 3u);

    /* Swap first two keys ("b", "a") and remove "c": triggers move + exit! */
    v = mk_str_("b"); LNV_CHECK_OK(lnv_store_set(st, "items[0].id", &v));
    v = mk_str_("Beta"); LNV_CHECK_OK(lnv_store_set(st, "items[0].name", &v));
    v = mk_str_("a"); LNV_CHECK_OK(lnv_store_set(st, "items[1].id", &v));
    v = mk_str_("Alpha"); LNV_CHECK_OK(lnv_store_set(st, "items[1].name", &v));
    v = mk_i32_(2); LNV_CHECK_OK(lnv_store_set(st, "items.count", &v));
    step_ui_(ui, 400.0f, 300.0f, 2032 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, list), 2u);

    /* 3. Hot reload mid-motion applies cleanly without crashing or leaking! */
    LNV_CHECK_OK(lnv_layout_apply_patch(inst, d2, NULL));
    step_ui_(ui, 400.0f, 300.0f, 2048 * LNV_NS_PER_MS);
    step_ui_(ui, 400.0f, 300.0f, 5000 * LNV_NS_PER_MS);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(d2);
    lnv_layout_doc_release(d1);
    lnv_ui_destroy(ui);
    lnv_store_destroy(st);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* KI-2177: two-way binding initial conversion mismatch and empty Tracks in style must not fail document
 * instantiation; non-finite style values from binary docs are skipped per RFC-0015 §4.3. */
static void test_ki2177_twoway_mismatch_and_style_edge_cases(void)
{
    static const char k_twoway[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "  { Switch; id = \"sw\"; checked = bind { \"x\", mode = \"twoway\" }; };\n"
        "  { Slider; id = \"sl\"; value = bind { \"x\", mode = \"twoway\" }; };\n"
        "  { Text; id = \"ok\"; text = \"alive\"; };\n"
        "}\n";
    static const char k_empty_tracks[] =
        "--! lnvl 1\n"
        "{ Grid; id = \"g\"; style = { columns = {}; }; }\n";
    static const char k_overflow_style[] =
        "--! lnvl 1\n"
        "{ Column; style = { width = 1e39; }; }\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    /* Case 1: two-way binding where model holds incompatible type ("hello" for Switch.checked & Slider.value)
     * skips those bindings and still instantiates the document. */
    v = mk_str_("hello");
    LNV_CHECK_OK(lnv_store_set(st, "x", &v));
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_twoway, sizeof(k_twoway) - 1u, NULL, &doc, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    diags = NULL;
    idesc = lnv_layout_instantiate_desc_default();
    idesc.model = lnv_store_model(st);
    LNV_CHECK_OK(lnv_layout_instantiate(ui, doc, &idesc, &inst));
    if (inst != NULL) {
        LnvNode ok_n = lnv_ui_find(ui, lnv_ui_root(ui), "ok");
        LNV_CHECK(ok_n.id != 0u);
        lnv_layout_instance_destroy(inst);
        inst = NULL;
    }
    lnv_layout_doc_release(doc);
    doc = NULL;

    /* Case 2: float overflow in style is rejected at check/load time (already caught by sema). */
    LNV_CHECK(lnv_layout_load_text(ctx, k_overflow_style, sizeof(k_overflow_style) - 1u, NULL, &doc, &diags) != LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    diags = NULL;
    if (doc != NULL) {
        lnv_layout_doc_release(doc);
        doc = NULL;
    }

    /* Case 3: empty Tracks `{}` inside style succeeds just like on a node. */
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_empty_tracks, sizeof(k_empty_tracks) - 1u, NULL, &doc, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);
    diags = NULL;
    idesc = lnv_layout_instantiate_desc_default();
    LNV_CHECK_OK(lnv_layout_instantiate(ui, doc, &idesc, &inst));
    if (inst != NULL) {
        LNV_CHECK(lnv_ui_find(ui, lnv_ui_root(ui), "g").id != 0u);
        lnv_layout_instance_destroy(inst);
        inst = NULL;
    }
    lnv_layout_doc_release(doc);

    lnv_ui_destroy(ui);
    lnv_store_destroy(st);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* KI-2176: legacy .lnvlb containing LNVL_VALP_NODE fails instantiation with an explanation in lnv_context_last_error. */
static void test_ki2176_legacy_lnvlb_noderef_sets_last_error(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Menu; { MenuItem; text = \"File\"; submenu = nil; }; }\n";
    const LnvAllocator *al = lnv_default_allocator();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *sdiags = NULL;
    LnvLayoutDoc *doc_nil = NULL;
    LnvLayoutDoc *doc_bin = NULL;
    LnvLayoutDiagList *ldiags = NULL;
    LnvLayoutInstance *inst = NULL;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    uint32_t i;
    bool mutated = false;
    const char *err = NULL;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);

    /* Positive control: submenu = nil still loads and instantiates cleanly. */
    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), NULL, &doc_nil, &ldiags) == LNV_OK);
    lnv_layout_diag_list_destroy(ldiags);
    ldiags = NULL;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc_nil, NULL, &inst) == LNV_OK);
    lnv_layout_instance_destroy(inst);
    inst = NULL;
    lnv_layout_doc_release(doc_nil);
    doc_nil = NULL;

    /* Synthesize a legacy .lnvlb carrying LNVL_VALP_NODE on MenuItem.submenu. */
    LNV_REQUIRE(lnvl_parse(al, k_src, strlen(k_src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &sdiags) == LNV_OK);
    lnvl_sema_diag_list_destroy(sdiags);
    lnvl_cst_destroy(cst);
    for (i = 0u; i < sdoc->val_count; ++i) {
        if (sdoc->vals[i].kind == LNVL_VALP_NONE) {
            sdoc->vals[i].kind = LNVL_VALP_NODE;
            sdoc->vals[i].u.node_idx = 0u;
            mutated = true;
            break;
        }
    }
    LNV_REQUIRE(mutated);
    LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
    lnvl_sema_doc_destroy(sdoc);

    LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &doc_bin, &ldiags) == LNV_OK);
    lnv_layout_diag_list_destroy(ldiags);
    ldiags = NULL;
    lnv_free(al, bin, bin_len, 1u);

    lnv_context_clear_error(ctx);
    LNV_CHECK_EQ_INT(lnv_layout_instantiate(ui, doc_bin, NULL, &inst), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(inst == NULL);
    err = lnv_context_last_error(ctx);
    LNV_CHECK(err != NULL && err[0] != '\0');
    if (err != NULL) {
        LNV_CHECK(strstr(err, "submenu") != NULL);
        LNV_CHECK(strstr(err, "LnvMenuModel") != NULL);
    }

    lnv_layout_doc_release(doc_bin);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== Colors beyond sRGB (RFC-0055 §4.6) ==================================================== */

static bool wc_near_(float a, float b) { return fabsf(a - b) <= 1e-6f * (1.0f + fabsf(b)); }

/* A brush of one color beyond sRGB, or a Color that is one. */
static void wc_check_(LnvValue v, LnvValueType type, LnvColor c, const char *what)
{
    const LnvColor8 n = lnv_color_fit_srgb8(c);
    bool ok = v.type == type;
    if (ok && type == LNV_VALUE_BRUSH) {
        const LnvPaint *p = &v.u.brush;
        ok = p->kind == (LNV_PAINT_SOLID | LNV_PAINT_WIDE) && memcmp(&p->color, &n, sizeof(n)) == 0 && wc_near_(p->p0.x, c.r) &&
             wc_near_(p->p0.y, c.g) && wc_near_(p->p1.x, c.b) && wc_near_(p->p1.y, c.a);
    } else if (ok) {
        const LnvColor *got = &v.u.wide.color;
        ok = memcmp(&v.u.wide.nearest, &n, sizeof(n)) == 0 && wc_near_(got->r, c.r) && wc_near_(got->g, c.g) && wc_near_(got->b, c.b) &&
             wc_near_(got->a, c.a);
    }
    if (!ok) {
        LnvColor got = v.u.wide.color;
        const LnvColor8 g8 = type == LNV_VALUE_BRUSH ? v.u.brush.color : v.u.wide.nearest;
        if (type == LNV_VALUE_BRUSH) {
            got.r = v.u.brush.p0.x;
            got.g = v.u.brush.p0.y;
            got.b = v.u.brush.p1.x;
            got.a = v.u.brush.p1.y;
        }
        lnv_test_failf(__FILE__, __LINE__, "%s: type %d, %.7g %.7g %.7g %.7g (%u %u %u %u), not %.7g %.7g %.7g %.7g (%u %u %u %u)", what, (int)v.type,
                       (double)got.r, (double)got.g, (double)got.b, (double)got.a, g8.r, g8.g, g8.b, g8.a, (double)c.r, (double)c.g, (double)c.b,
                       (double)c.a, n.r, n.g, n.b, n.a);
    }
}

static void wc_check_gradient_(LnvValue v, LnvColor a, LnvColor b, const char *what)
{
    const LnvColor want[2] = {a, b};
    const LnvWideStop *stops;
    uint32_t i;
    if (v.type != LNV_VALUE_BRUSH || v.u.brush.kind != (LNV_PAINT_LINEAR_GRADIENT | LNV_PAINT_WIDE) || v.u.brush.stop_count != 2u) {
        lnv_test_failf(__FILE__, __LINE__, "%s: type %d", what, (int)v.type);
        return;
    }
    stops = (const LnvWideStop *)(const void *)v.u.brush.stops;
    for (i = 0u; i < 2u; ++i) {
        const LnvWideStop *w = &stops[i];
        const LnvColor8 n = lnv_color_fit_srgb8(want[i]);
        if (w->stop.offset != (float)i || memcmp(&w->stop.color, &n, sizeof(n)) != 0 || !wc_near_(w->color.r, want[i].r) ||
            !wc_near_(w->color.g, want[i].g) || !wc_near_(w->color.b, want[i].b) || !wc_near_(w->color.a, want[i].a)) {
            lnv_test_failf(__FILE__, __LINE__, "%s: stop %u", what, (unsigned)i);
        }
    }
}

/* As text and compiled: properties, gradients, tokens of a theme, parameters of a component (which outlive the document they come
 * from), bindings, and reloading a layout in which one digit of a color changed. */
static void test_wide_colors(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Two\"; params = { bg = \"Brush\", fg = \"Color\", fade = \"Brush\" };\n"
        "    { Column; background = param \"bg\"; foreground = param \"fg\";\n"
        "      { Panel; background = param \"fade\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://fx.lnvl\" }; background = \"color(display-p3 1 0.45 0.1)\"; foreground = \"oklch(0.72 0.3 145 / 0.5)\";\n"
        "  { Panel; id = \"fade\"; background = { type = \"linear\", from = { 0, 0 }, to = { 1, 0 },\n"
        "      stops = { { 0, \"color(display-p3 1 0 0)\" }, { 1, \"#0000FF\" } } }; };\n"
        "  { Two; id = \"two\"; bg = \"color(display-p3 0 1 0)\"; fg = \"color(display-p3 1 0 1)\";\n"
        "      fade = { type = \"linear\", from = { 0, 0 }, to = { 1, 0 }, stops = { { 0, \"#FFFFFF\" }, { 1, \"color(display-p3 0 1 0)\" } } }; };\n"
        "  { Panel; id = \"accent\"; background = theme \"color.accent\"; foreground = theme \"color.text\"; };\n"
        "  { Panel; id = \"hot\"; background = bind \"hot\"; };\n"
        "}\n";
    static const char k_theme[] =
        "--! lnvl 1\n{ Theme; name = \"W\"; base = \"dark\"; tokens = { [\"color.accent\"] = \"color(display-p3 1 0.2 0.1)\";\n"
        "  [\"color.text\"] = \"oklch(0.6 0.3 30)\"; [\"brand.again\"] = theme \"color.text\"; }; }\n";
    const LnvColor hot = lnv_color_light(lnv_color_p3(1.0f, 1.0f, 1.0f, 1.0f), 3.0f);
    LnvOklch green, ink;
    uint32_t binary;
    green.L = 0.72f;
    green.C = 0.3f;
    green.h_deg = 145.0f;
    green.alpha = 0.5f;
    ink.L = 0.6f;
    ink.C = 0.3f;
    ink.h_deg = 30.0f;
    ink.alpha = 1.0f;
    fx_lib_ = k_lib;
    for (binary = 0u; binary < 2u; ++binary) {
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvStore *store = NULL;
        LnvTheme *theme = NULL;
        LnvLayoutDoc *doc, *tdoc, *next;
        LnvLayoutInstance *inst = NULL;
        LnvNode root, two;
        LnvValue v, set = lnv_value_color_wide(hot);
        char changed[sizeof(k_src)];
        char *at;
        cd.flags = LNV_CONTEXT_TRACK_ALLOCATIONS | LNV_CONTEXT_PANIC_ON_LEAK | LNV_CONTEXT_CHECK_THREAD;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        tdoc = fx_load_(ctx, k_theme, binary != 0u);
        LNV_REQUIRE(lnv_layout_doc_create_theme(tdoc, NULL, &theme) == LNV_OK);
        lnv_layout_doc_release(tdoc);
        LNV_CHECK_OK(lnv_theme_token(theme, "brand.again", &v));
        wc_check_(v, LNV_VALUE_COLOR_WIDE, lnv_oklch_to_linear(ink), "a token that is another");
        LNV_CHECK_OK(lnv_ui_set_theme(ui, theme));
        LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
        LNV_CHECK_OK(lnv_store_set(store, "hot", &set));

        doc = fx_load_(ctx, k_src, binary != 0u);
        idesc.model = lnv_store_model(store);
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
        root = lnv_layout_instance_root(inst);
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), root));
        lnv_layout_doc_release(doc);
        step_ui_(ui, 400.0f, 300.0f, 0u);

        LNV_CHECK_OK(lnv_node_get(ui, root, LNV_PROP_BACKGROUND, &v));
        wc_check_(v, LNV_VALUE_BRUSH, lnv_color_p3(1.0f, 0.45f, 0.1f, 1.0f), "background");
        LNV_CHECK_OK(lnv_node_get(ui, root, LNV_PROP_FOREGROUND, &v));
        wc_check_(v, LNV_VALUE_COLOR_WIDE, lnv_oklch_to_linear(green), "foreground");
        wc_check_gradient_(fx_get_(ui, "fade", LNV_PROP_BACKGROUND), lnv_color_p3(1.0f, 0.0f, 0.0f, 1.0f),
                           lnv_color8_to_linear(lnv_color8(0, 0, 255, 255)), "gradient");
        two = lnv_node_next_sibling(ui, lnv_ui_find(ui, root, "fade"));
        LNV_CHECK_OK(lnv_node_get(ui, two, LNV_PROP_BACKGROUND, &v));
        wc_check_(v, LNV_VALUE_BRUSH, lnv_color_p3(0.0f, 1.0f, 0.0f, 1.0f), "parameter that is a brush");
        LNV_CHECK_OK(lnv_node_get(ui, two, LNV_PROP_FOREGROUND, &v));
        wc_check_(v, LNV_VALUE_COLOR_WIDE, lnv_color_p3(1.0f, 0.0f, 1.0f, 1.0f), "parameter that is a color");
        LNV_CHECK_OK(lnv_node_get(ui, lnv_node_first_child(ui, two), LNV_PROP_BACKGROUND, &v));
        wc_check_gradient_(v, lnv_color8_to_linear(lnv_color8(255, 255, 255, 255)), lnv_color_p3(0.0f, 1.0f, 0.0f, 1.0f), "parameter that is a gradient");
        wc_check_(fx_get_(ui, "accent", LNV_PROP_BACKGROUND), LNV_VALUE_BRUSH, lnv_color_p3(1.0f, 0.2f, 0.1f, 1.0f), "token in a brush");
        wc_check_(fx_get_(ui, "accent", LNV_PROP_FOREGROUND), LNV_VALUE_COLOR_WIDE, lnv_oklch_to_linear(ink), "token");
        v = fx_get_(ui, "hot", LNV_PROP_BACKGROUND);   /* an expression has sRGB colors only: the nearest one */
        LNV_CHECK(v.type == LNV_VALUE_BRUSH && v.u.brush.kind == LNV_PAINT_SOLID && v.u.brush.color.r == 255u && v.u.brush.color.g == 255u &&
                  v.u.brush.color.b == 255u && v.u.brush.color.a == 255u);

        /* One digit that the nearest color does not show */
        memcpy(changed, k_src, sizeof(changed));
        at = strstr(changed, "0.72 0.3 145");
        LNV_REQUIRE(at != NULL);
        at[3] = '3';
        green.L = 0.73f;
        next = fx_load_(ctx, changed, binary != 0u);
        LNV_CHECK_OK(lnv_layout_apply_patch(inst, next, NULL));
        lnv_layout_doc_release(next);
        step_ui_(ui, 400.0f, 300.0f, 16u);
        LNV_CHECK_OK(lnv_node_get(ui, lnv_layout_instance_root(inst), LNV_PROP_FOREGROUND, &v));
        wc_check_(v, LNV_VALUE_COLOR_WIDE, lnv_oklch_to_linear(green), "reloaded");
        green.L = 0.72f;

        lnv_layout_instance_destroy(inst);
        lnv_ui_destroy(ui);
        lnv_store_destroy(store);
        lnv_theme_release(theme);
        lnv_context_destroy(ctx);
    }
    fx_lib_ = k_fx_lib_;
}

/* KI-1103: Hot-reload apply_patch on a keyed Repeat must patch matched items in place, preserving
 * focus and uncommitted TextField text, rebuilding only changed templates, and rebuilding unkeyed Repeats. */
static void test_ki1103_repeat_hot_reload_in_place(void)
{
    static const char k_keyed_v1[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Repeat; items = bind \"items\"; key = \"id\";\n"
        "    { Row; gap = 4;\n"
        "      { Text; text = bind \"item.label\"; };\n"
        "      { TextField; placeholder = \"old\"; };\n"
        "    };\n"
        "  };\n"
        "  { Text; id = \"tail\"; text = \"TAIL\"; };\n"
        "}\n";
    static const char k_keyed_v2[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Repeat; items = bind \"items\"; key = \"id\";\n"
        "    { Row; gap = 12;\n"
        "      { Text; text = bind \"item.label\"; };\n"
        "      { TextField; placeholder = \"new\"; };\n"
        "    };\n"
        "  };\n"
        "  { Text; id = \"tail\"; text = \"TAIL\"; };\n"
        "}\n";
    static const char k_keyed_v3_tpl_change[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\";\n"
        "  { Repeat; items = bind \"items\"; key = \"id\";\n"
        "    { Column;\n"
        "      { Text; text = bind \"item.label\"; };\n"
        "    };\n"
        "  };\n"
        "  { Text; id = \"tail\"; text = \"TAIL\"; };\n"
        "}\n";
    static const char k_unkeyed_v1[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "  { Repeat; items = bind \"items\";\n"
        "    { TextField; placeholder = \"u1\"; };\n"
        "  };\n"
        "}\n";
    static const char k_unkeyed_v2[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "  { Repeat; items = bind \"items\";\n"
        "    { TextField; placeholder = \"u2\"; };\n"
        "  };\n"
        "}\n";

    /* Part 1: keyed Repeat in-place patch preserves handles, focus, and uncommitted TextField text,
     * then rebuilds cleanly when item template root class changes (Row -> Column). */
    {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvStore *st = NULL;
        LnvLayoutDoc *d1 = NULL, *d2 = NULL, *d3 = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        LnvLayoutPatchStats stats;
        LnvNode root, row0, row1, row2, tf1, tail;
        LnvValue v;
        const char *s;
        LnvEvent ev;

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
        v = mk_i32_(3); LNV_CHECK_OK(lnv_store_set(st, "items.count", &v));
        v = mk_str_("a"); LNV_CHECK_OK(lnv_store_set(st, "items[0].id", &v));
        v = mk_str_("Alpha"); LNV_CHECK_OK(lnv_store_set(st, "items[0].label", &v));
        v = mk_str_("b"); LNV_CHECK_OK(lnv_store_set(st, "items[1].id", &v));
        v = mk_str_("Beta"); LNV_CHECK_OK(lnv_store_set(st, "items[1].label", &v));
        v = mk_str_("c"); LNV_CHECK_OK(lnv_store_set(st, "items[2].id", &v));
        v = mk_str_("Gamma"); LNV_CHECK_OK(lnv_store_set(st, "items[2].label", &v));

        LNV_REQUIRE(lnv_layout_load_text(ctx, k_keyed_v1, strlen(k_keyed_v1), NULL, &d1, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_layout_load_text(ctx, k_keyed_v2, strlen(k_keyed_v2), NULL, &d2, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_layout_load_text(ctx, k_keyed_v3_tpl_change, strlen(k_keyed_v3_tpl_change), NULL, &d3, NULL) == LNV_OK);
        idesc.model = lnv_store_model(st);
        LNV_REQUIRE(lnv_layout_instantiate(ui, d1, &idesc, &inst) == LNV_OK);
        step_ui_(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

        root = lnv_layout_instance_root(inst);
        LNV_REQUIRE(lnv_node_child_count(ui, root) == 4u);
        row0 = lnv_node_first_child(ui, root);
        row1 = lnv_node_next_sibling(ui, row0);
        row2 = lnv_node_next_sibling(ui, row1);
        tail = lnv_node_next_sibling(ui, row2);
        tf1 = lnv_node_next_sibling(ui, lnv_node_first_child(ui, row1));
        LNV_REQUIRE(!lnv_node_is_null(tf1));

        LNV_CHECK_OK(lnv_node_focus(ui, tf1, LNV_FOCUS_PROGRAM));
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TEXT_INPUT;
        ev.timestamp_ns = 32 * LNV_NS_PER_MS;
        ev.u.text.text = "draft-beta";
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        step_ui_(ui, 400.0f, 300.0f, 32 * LNV_NS_PER_MS);
        LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), tf1));

        /* Patch v1 -> v2: all 3 keyed rows & their TextFields must be preserved in place. */
        memset(&stats, 0, sizeof(stats));
        LNV_REQUIRE(lnv_layout_apply_patch(inst, d2, &stats) == LNV_OK);
        step_ui_(ui, 400.0f, 300.0f, 48 * LNV_NS_PER_MS);

        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 4u);
        LNV_CHECK(lnv_node_eq(lnv_node_first_child(ui, root), row0));
        LNV_CHECK(lnv_node_eq(lnv_node_next_sibling(ui, row0), row1));
        LNV_CHECK(lnv_node_eq(lnv_node_next_sibling(ui, row1), row2));
        LNV_CHECK(lnv_node_eq(lnv_node_next_sibling(ui, row2), tail));
        LNV_CHECK(lnv_node_eq(lnv_ui_focused(ui), tf1));
        s = lnv_node_get_string(ui, tf1, LNV_PROP_TEXT, NULL);
        LNV_CHECK(s != NULL && strcmp(s, "draft-beta") == 0);
        s = lnv_node_get_string(ui, tf1, LNV_PROP_PLACEHOLDER, NULL);
        LNV_CHECK(s != NULL && strcmp(s, "new") == 0);
        LNV_CHECK_EQ_U64(stats.nodes_created, 0u);
        LNV_CHECK_EQ_U64(stats.nodes_destroyed, 0u);
        LNV_CHECK(stats.nodes_preserved >= 10u);

        /* Reactive binding on preserved item must still update after patch. */
        v = mk_str_("Beta2"); LNV_CHECK_OK(lnv_store_set(st, "items[1].label", &v));
        step_ui_(ui, 400.0f, 300.0f, 64 * LNV_NS_PER_MS);
        s = lnv_node_get_string(ui, lnv_node_first_child(ui, row1), LNV_PROP_TEXT, NULL);
        LNV_CHECK(s != NULL && strcmp(s, "Beta2") == 0);

        /* Patch v2 -> v3: item template root changed Row -> Column, so rows rebuild cleanly. */
        LNV_REQUIRE(lnv_layout_apply_patch(inst, d3, &stats) == LNV_OK);
        step_ui_(ui, 400.0f, 300.0f, 80 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 4u);
        LNV_CHECK(!lnv_node_is_valid(ui, row1));
        LNV_CHECK(lnv_node_eq(lnv_node_last_child(ui, root), tail));

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(d3);
        lnv_layout_doc_release(d2);
        lnv_layout_doc_release(d1);
        lnv_ui_destroy(ui);
        lnv_store_destroy(st);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }

    /* Part 2: unkeyed Repeat still rebuilds its items on hot reload. */
    {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvStore *st = NULL;
        LnvLayoutDoc *d1 = NULL, *d2 = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        LnvNode root, tf0_old, tf0_new;
        LnvValue v;

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
        v = mk_i32_(2); LNV_CHECK_OK(lnv_store_set(st, "items.count", &v));
        LNV_REQUIRE(lnv_layout_load_text(ctx, k_unkeyed_v1, strlen(k_unkeyed_v1), NULL, &d1, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_layout_load_text(ctx, k_unkeyed_v2, strlen(k_unkeyed_v2), NULL, &d2, NULL) == LNV_OK);
        idesc.model = lnv_store_model(st);
        LNV_REQUIRE(lnv_layout_instantiate(ui, d1, &idesc, &inst) == LNV_OK);
        root = lnv_layout_instance_root(inst);
        tf0_old = lnv_node_first_child(ui, root);
        LNV_REQUIRE(!lnv_node_is_null(tf0_old));

        LNV_REQUIRE(lnv_layout_apply_patch(inst, d2, NULL) == LNV_OK);
        tf0_new = lnv_node_first_child(ui, root);
        LNV_CHECK(!lnv_node_is_null(tf0_new));
        LNV_CHECK(!lnv_node_eq(tf0_new, tf0_old));

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(d2);
        lnv_layout_doc_release(d1);
        lnv_ui_destroy(ui);
        lnv_store_destroy(st);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }

    /* Part 3: OOM sweep during keyed Repeat apply_patch leaves zero leaks and retries cleanly. */
    {
        int64_t at;
        for (at = 0; at < 80; ++at) {
            TestAllocCtx_ ta;
            LnvAllocator al;
            LnvContextDesc cd = lnv_context_desc_default();
            LnvContext *ctx = NULL;
            LnvUi *ui = NULL;
            LnvStore *st = NULL;
            LnvLayoutDoc *d1 = NULL, *d2 = NULL;
            LnvLayoutInstance *inst = NULL;
            LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
            LnvValue v;
            LnvResult r;

            ta_init_(&ta, &al);
            cd.allocator = &al;
            LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
            LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
            LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
            v = mk_i32_(2); LNV_CHECK_OK(lnv_store_set(st, "items.count", &v));
            v = mk_str_("a"); LNV_CHECK_OK(lnv_store_set(st, "items[0].id", &v));
            v = mk_str_("A"); LNV_CHECK_OK(lnv_store_set(st, "items[0].label", &v));
            v = mk_str_("b"); LNV_CHECK_OK(lnv_store_set(st, "items[1].id", &v));
            v = mk_str_("B"); LNV_CHECK_OK(lnv_store_set(st, "items[1].label", &v));
            LNV_REQUIRE(lnv_layout_load_text(ctx, k_keyed_v1, strlen(k_keyed_v1), NULL, &d1, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_layout_load_text(ctx, k_keyed_v2, strlen(k_keyed_v2), NULL, &d2, NULL) == LNV_OK);
            idesc.model = lnv_store_model(st);
            LNV_REQUIRE(lnv_layout_instantiate(ui, d1, &idesc, &inst) == LNV_OK);

            ta.fail_after = at;
            ta.only_once = false;
            r = lnv_layout_apply_patch(inst, d2, NULL);
            ta.fail_after = -1;
            if (r != LNV_OK) {
                LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                LNV_CHECK_OK(lnv_layout_apply_patch(inst, d2, NULL));
            }
            lnv_layout_instance_destroy(inst);
            lnv_layout_doc_release(d2);
            lnv_layout_doc_release(d1);
            lnv_ui_destroy(ui);
            lnv_store_destroy(st);
            LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
            lnv_context_destroy(ctx);
            if (r == LNV_OK && !ta.failed_once) break;
        }
    }
}

static uint32_t g_vm_f32_ovf_errs_ = 0u;
static LnvResult g_vm_f32_ovf_last_ = LNV_OK;
static uint32_t g_vm_f32_tr_nonfinite_ = 0u;

static void vm_f32_ovf_err_cb_(void *user, LnvNode node, LnvPropId prop, LnvResult error, const char *message)
{
    LNV_UNUSED(user);
    LNV_UNUSED(node);
    LNV_UNUSED(prop);
    LNV_UNUSED(message);
    g_vm_f32_ovf_errs_++;
    g_vm_f32_ovf_last_ = error;
}

static LnvResult vm_f32_tr_cb_(void *user, const char *key, const LnvValue *args, uint32_t argc, LnvStrBuf *out_utf8)
{
    uint32_t i;
    LNV_UNUSED(user);
    for (i = 0u; i < argc; ++i) {
        if (args[i].type == LNV_VALUE_FLOAT && !isfinite((double)args[i].u.f)) {
            g_vm_f32_tr_nonfinite_++;
        }
    }
    return lnv_strbuf_append_cstr(out_utf8, key != NULL ? key : "");
}

/* Audit LT7: double -> float narrowing in FLOAT/LENGTH props and tr() args must reject |x| > FLT_MAX
 * with LNV_ERR_OVERFLOW instead of UB float-cast-overflow producing +Inf/-Inf. */
static void test_vm_double_to_float_overflow(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    { Text; id = \"f\"; opacity = bind \"x * 100000000000000000000.0\"; };\n"
        "    { Text; id = \"l\"; width = bind \"-x * 100000000000000000000.0\"; };\n"
        "    { Text; id = \"t\"; text = tr(\"fmt\", bind \"x * 100000000000000000000.0\"); };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    LnvValue v;
    LnvNode nf, nl;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = 1.0e20f; /* 1e20 * 1e20 = 1e40 > FLT_MAX (~3.4e38) */
    LNV_CHECK_OK(lnv_store_set(st, "x", &v));

    LNV_REQUIRE(lnv_layout_load_text(ctx, k_src, strlen(k_src), NULL, &doc, &diags) == LNV_OK);
    lnv_layout_diag_list_destroy(diags);

    g_vm_f32_ovf_errs_ = 0u;
    g_vm_f32_ovf_last_ = LNV_OK;
    g_vm_f32_tr_nonfinite_ = 0u;
    hooks.resolve_tr = vm_f32_tr_cb_;
    idesc.model = lnv_store_model(st);
    idesc.hooks = &hooks;
    idesc.on_eval_error = vm_f32_ovf_err_cb_;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    step_ui_(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);

    LNV_CHECK(g_vm_f32_ovf_errs_ >= 3u);
    LNV_CHECK_EQ_INT(g_vm_f32_ovf_last_, LNV_ERR_OVERFLOW);
    LNV_CHECK_EQ_U64(g_vm_f32_tr_nonfinite_, 0u);

    nf = lnv_ui_find(ui, lnv_ui_root(ui), "f");
    nl = lnv_ui_find(ui, lnv_ui_root(ui), "l");
    LNV_REQUIRE(nf.id != 0u && nl.id != 0u);
    memset(&v, 0, sizeof(v));
    if (lnv_node_get(ui, nf, LNV_PROP_OPACITY, &v) == LNV_OK && v.type == LNV_VALUE_FLOAT) {
        LNV_CHECK(isfinite((double)v.u.f));
    }
    memset(&v, 0, sizeof(v));
    if (lnv_node_get(ui, nl, LNV_PROP_WIDTH, &v) == LNV_OK && v.type == LNV_VALUE_LENGTH) {
        LNV_CHECK(isfinite((double)v.u.length.value));
    }

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    lnv_store_destroy(st);
    lnv_context_destroy(ctx);
}

/* Audit LT8: LNVL_OP_INDEX_GET must not pass a non-NUL-terminated string slice (such as trim() on
 * a constant string) to resolve_runtime_path_ which calls strlen(), clobbering blen with trailing
 * characters that were trimmed off and bypassing dyn_path_chars_valid_. */
static void test_vm_index_get_trimmed_slice(void)
{
    static const char k_dyn[] =
        "--! lnvl 1\n{ Column; { Text; id = \"t\"; text = bind { \"base[idx + 0]\", mode = \"onetime\" }; }; }\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    const LnvAllocator *al = NULL;
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sdoc = NULL;
    LnvlSemaDiagList *diags = NULL;
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *ldiags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvValue v;
    LnvNode nt;
    const char *got;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    al = lnv_context_allocator(ctx);

    v = mk_str_("trimmed_ok");
    LNV_CHECK_OK(lnv_store_set(st, "items[0]", &v));

    LNV_REQUIRE(lnvl_parse(al, k_dyn, strlen(k_dyn), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
    LNV_REQUIRE(lnvl_sema_analyze(al, cst, NULL, &sdoc, &diags) == LNV_OK);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);

    /* Replace bytecode with: PUSH_STR("  items  ") -> CALL(TRIM, 1) -> PUSH_I64(0) -> INDEX_GET("") -> RET. */
    LNV_REQUIRE(sdoc->bcod_count >= 1u && sdoc->bcods[0].str_count >= 2u && sdoc->bcods[0].i64_count >= 1u);
    {
        uint32_t si_base = sdoc->u32_pool[sdoc->bcods[0].str_start];
        uint32_t si_suf = sdoc->u32_pool[sdoc->bcods[0].str_start + 1u];
        uint32_t old_start = sdoc->bcods[0].code_start;
        uint32_t old_len = sdoc->bcods[0].code_len;
        uint8_t *old_bytes = sdoc->bcod_bytes;
        uint8_t prog[16];
        uint32_t bi = 0u;
        const char *padded = "  items  ";
        size_t padded_len = strlen(padded);
        char *buf = (char *)lnv_alloc(al, padded_len + 1u, 1u);
        char *empty_suf = (char *)lnv_alloc(al, 1u, 1u);
        LNV_REQUIRE(buf != NULL && empty_suf != NULL);
        memcpy(buf, padded, padded_len + 1u);
        empty_suf[0] = '\0';
        lnv_free(al, sdoc->strings[si_base], (size_t)sdoc->string_lens[si_base] + 1u, 1u);
        sdoc->strings[si_base] = buf;
        sdoc->string_lens[si_base] = (uint32_t)padded_len;
        lnv_free(al, sdoc->strings[si_suf], (size_t)sdoc->string_lens[si_suf] + 1u, 1u);
        sdoc->strings[si_suf] = empty_suf;
        sdoc->string_lens[si_suf] = 0u;

        prog[bi++] = LNVL_OP_PUSH_STR; prog[bi++] = 0u; prog[bi++] = 0u;
        prog[bi++] = LNVL_OP_CALL; prog[bi++] = (uint8_t)LNVL_BFN_TRIM; prog[bi++] = 1u;
        prog[bi++] = LNVL_OP_PUSH_I64; prog[bi++] = 0u; prog[bi++] = 0u;
        prog[bi++] = LNVL_OP_INDEX_GET; prog[bi++] = 1u; prog[bi++] = 0u;
        prog[bi++] = LNVL_OP_RET;
        sdoc->bcod_bytes = prog;
        sdoc->bcods[0].code_start = 0u;
        sdoc->bcods[0].code_len = bi;
        sdoc->bcods[0].dep_count = 0u;
        LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
        sdoc->bcod_bytes = old_bytes;
        sdoc->bcods[0].code_start = old_start;
        sdoc->bcods[0].code_len = old_len;
    }
    lnvl_sema_doc_destroy(sdoc);

    LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &doc, &ldiags) == LNV_OK);
    lnv_layout_diag_list_destroy(ldiags);
    lnv_free(al, bin, bin_len, 1u);

    {
        LnvResult eval_err = LNV_OK;
        idesc.model = lnv_store_model(st);
        idesc.on_eval_error = b4_err_cb_;
        idesc.user = &eval_err;
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
        step_ui_(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_INT(eval_err, LNV_OK);
    }
    nt = lnv_ui_find(ui, lnv_ui_root(ui), "t");
    LNV_REQUIRE(nt.id != 0u);
    got = lnv_node_get_string(ui, nt, LNV_PROP_TEXT, NULL);
    LNV_CHECK(got != NULL && strcmp(got, "trimmed_ok") == 0);

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    lnv_store_destroy(st);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(layout_runtime) = {
    { "layout.runtime.load_text_binary_uri_and_theme",   test_load_text_binary_uri_and_theme },
    { "layout.runtime.bindings_vm_limits_and_zero_alloc",test_bindings_vm_limits_and_zero_alloc },
    { "layout.runtime.repeat_when_and_components",       test_repeat_when_and_components },
    { "layout.runtime.hot_reload_and_oom_contract",      test_hot_reload_and_oom_contract },
    { "layout.runtime.golden_text_equals_binary",        test_golden_text_equals_binary },
    { "layout.runtime.perf_1000_nodes_lnvlb",            test_perf_1000_nodes_lnvlb },
    { "layout.runtime.review_blocking_fixes",            test_review_blocking_fixes },
    { "layout.runtime.qa_theme_pool_amplification_limit", test_qa_theme_pool_amplification_limit },
    { "layout.runtime.qa_tr_multiple_string_bindings",    test_qa_tr_multiple_string_bindings },
    { "layout.runtime.qa_set_model_partial_failure_unsubs_twoway", test_qa_set_model_partial_failure_unsubs_twoway },
    { "layout.runtime.qa_callback_reentry_destroy_patch_set_model", test_qa_callback_reentry_destroy_patch_set_model },
    { "layout.runtime.qa_nested_component_root_params_scope_and_no_leak", test_qa_nested_component_root_params_scope_and_no_leak },
    { "layout.runtime.qa_load_uri_sets_last_error_and_diag_get_zeros", test_qa_load_uri_sets_last_error_and_diag_get_zeros },
    { "layout.runtime.fuzz_when_sync_recursion_guard", test_fuzz_when_sync_recursion_guard },
    { "layout.runtime.ki299_when_self_deactivate", test_ki299_when_self_deactivate },
    { "layout.runtime.ki299_repeat_count_reentry", test_ki299_repeat_count_reentry },
    { "layout.runtime.ki299_nested_when_uaf_guard", test_ki299_nested_when_uaf_guard },
    { "layout.runtime.ki299_cycle_cap_warn", test_ki299_cycle_cap_warn },
    { "layout.runtime.ki299_prop_cb_sync_guard", test_ki299_prop_cb_sync_guard },
    { "layout.runtime.b4_a_set_model_no_double_sub", test_b4_a_set_model_no_double_sub },
    { "layout.runtime.b4_b_proxy_get_tr_reentry", test_b4_b_proxy_get_tr_reentry },
    { "layout.runtime.b4_c_repeat_zero_children_lnvlb", test_b4_c_repeat_zero_children_lnvlb },
    { "layout.runtime.b4_d_reorder_multi_ui_and_self_patch", test_b4_d_reorder_multi_ui_and_self_patch },
    { "layout.runtime.b4_e_single_child_hot_reload", test_b4_e_single_child_hot_reload },
    { "layout.runtime.b4_f_slot_scope_when_repeat_params", test_b4_f_slot_scope_when_repeat_params },
    { "layout.runtime.b4_g_patch_invalid_prop_atomic", test_b4_g_patch_invalid_prop_atomic },
    { "layout.runtime.b4_h_strt_embedded_nul", test_b4_h_strt_embedded_nul },
    { "layout.runtime.b4_i_vm_scratch_limit", test_b4_i_vm_scratch_limit },
    { "layout.runtime.b4_k_partial_oom_exact_free", test_b4_k_partial_oom_exact_free },
    { "layout.runtime.b4_l_repeat_sync_fail_keeps_reused", test_b4_l_repeat_sync_fail_keeps_reused },
    { "layout.runtime.b4_m_bind_slot_reuse", test_b4_m_bind_slot_reuse },
    { "layout.runtime.b4_s_destroy_reentrant_unsubscribe", test_b4_s_destroy_reentrant_unsubscribe },
    { "layout.runtime.ki1065_unknown_enum_and_type_mismatch_skipped", test_ki1065_unknown_enum_and_type_mismatch_skipped },
    { "layout.runtime.ki1065_rollback_to_old_doc_oom_converges", test_ki1065_rollback_to_old_doc_oom_converges },
    { "layout.runtime.ki1065_inapplicable_bind_skipped", test_ki1065_inapplicable_bind_skipped },
    { "layout.runtime.ki1065_patch_bind_prealloc_oom", test_ki1065_patch_bind_prealloc_oom },
    { "layout.runtime.b4_j_comp_brush_params_isolated", test_b4_j_comp_brush_params_isolated },
    { "layout.runtime.b4_n_inline_style_uses_parent_theme", test_b4_n_inline_style_uses_parent_theme },
    { "layout.runtime.b4_o_float_to_int32_overflow_checked", test_b4_o_float_to_int32_overflow_checked },
    { "layout.runtime.b4_o_repeat_float_count_ubsan", test_b4_o_repeat_float_count_ubsan },
    { "layout.runtime.b4_p_binary_valp_and_styl_bounds", test_b4_p_binary_valp_and_styl_bounds },
    { "layout.runtime.b4_q_destroy_wrong_thread", test_b4_q_destroy_wrong_thread },
    { "layout.runtime.b4_r_repeat_prefix_overflow_and_dyn_path", test_b4_r_repeat_prefix_overflow_and_dyn_path },
    { "layout.runtime.b4_t_stray_slot_patch", test_b4_t_stray_slot_patch },
    { "layout.runtime.b4_v_theme_unknown_enum_fails", test_b4_v_theme_unknown_enum_fails },
    { "layout.runtime.b4_w_bytes_huge_and_enc_limit", test_b4_w_bytes_huge_and_enc_limit },
    { "layout.runtime.pr388_review_fixes", test_pr388_review_fixes },
    { "layout.runtime.drop_without_a_handler", test_drop_without_a_handler },
    { "layout.runtime.effects", test_effects },
    { "layout.runtime.effects_param_token", test_effects_param_token },
    { "layout.runtime.effects_amplification", test_effects_amplification },
    { "layout.runtime.effects_oom", test_effects_oom },
    { "layout.runtime.ki1104_concat_scratch_and_single_tr_call", test_ki1104_concat_scratch_and_single_tr_call },
    { "layout.runtime.edge_fade_prop", test_edge_fade_prop },
    { "layout.runtime.ki1320_theme_tokens_earlier_ref", test_ki1320_theme_tokens_earlier_ref },
    { "layout.runtime.ki1321_inline_style_param", test_ki1321_inline_style_param },
    { "layout.runtime.ki1309_deferred_params_in_repeat_slot_fallback", test_ki1309_deferred_params_in_repeat_slot_fallback },
    { "layout.runtime.ki1310_forwarded_slots_and_named_slots", test_ki1310_forwarded_slots_and_named_slots },
    { "layout.runtime.ki1314_hot_reload_theme_token", test_ki1314_hot_reload_theme_token },
    { "layout.runtime.ki1315_comp_eval_params_error_and_destroy", test_ki1315_comp_eval_params_error_and_destroy },
    { "layout.runtime.ki1316_instantiate_read_only_precondition", test_ki1316_instantiate_read_only_precondition },
    { "layout.runtime.ki1311_apply_patch_failure_hygiene_and_retry", test_ki1311_apply_patch_failure_hygiene_and_retry },
    { "layout.runtime.ki1312_set_model_full_traversal_and_null_twoway_fallback", test_ki1312_set_model_full_traversal_and_null_twoway_fallback },
    { "layout.runtime.ki1317_repeat_key_destroy_null_and_single_child", test_ki1317_repeat_key_destroy_null_and_single_child },
    { "layout.runtime.ki1317_single_child_row_theme", test_ki1317_single_child_row_theme },
    { "layout.runtime.doc_tabs_lnvl_and_hot_reload", test_doc_tabs_lnvl_and_hot_reload },
    { "layout.runtime.ki1324_when_param_truthiness", test_ki1324_when_param_truthiness },
    { "layout.runtime.rfc0044_const_param_alloc_count", test_rfc0044_const_param_alloc_count },
    { "layout.runtime.motion_when_repeat_comp_hot_reload", test_motion_when_repeat_comp_hot_reload },
    { "layout.runtime.ki2177_twoway_mismatch_and_style_edge_cases", test_ki2177_twoway_mismatch_and_style_edge_cases },
    { "layout.runtime.ki2176_legacy_lnvlb_noderef_sets_last_error", test_ki2176_legacy_lnvlb_noderef_sets_last_error },
    { "layout.runtime.wide_colors", test_wide_colors },
    { "layout.runtime.ki1103_repeat_hot_reload_in_place", test_ki1103_repeat_hot_reload_in_place },
    { "layout.runtime.vm_double_to_float_overflow", test_vm_double_to_float_overflow },
    { "layout.runtime.vm_index_get_trimmed_slice", test_vm_index_get_trimmed_slice },
};
LNV_TEST_SUITE_COUNT(layout_runtime);
