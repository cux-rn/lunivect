/*
 * Lunivect Layout Runtime - RFC-0044 component parameter binding tests (T3-LAY-04).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/layout.h"
#include "lunivect/ui.h"
#include "lnvl_binary.h"
#include "lnvl_sema.h"
#include "lnvl_syntax.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Minimal Local Fixtures ================================================================= */

typedef struct PbAllocCtx_ {
    const LnvAllocator *inner;
    uint64_t            allocs;
    int64_t             fail_after;
    bool                fail_once;
    bool                failed;
} PbAllocCtx_;

static void *pb_alloc_(void *u, size_t sz, size_t al)
{
    PbAllocCtx_ *c = (PbAllocCtx_ *)u;
    if (c->fail_after >= 0) {
        if (c->fail_after == 0) {
            c->failed = true;
            if (c->fail_once) c->fail_after = -1;
            return NULL;
        }
        c->fail_after--;
    }
    c->allocs++;
    return c->inner->alloc(c->inner->user, sz, al);
}

static void *pb_realloc_(void *u, void *p, size_t osz, size_t nsz, size_t al)
{
    PbAllocCtx_ *c = (PbAllocCtx_ *)u;
    if (c->fail_after >= 0) {
        if (c->fail_after == 0) {
            c->failed = true;
            if (c->fail_once) c->fail_after = -1;
            return NULL;
        }
        c->fail_after--;
    }
    return c->inner->realloc(c->inner->user, p, osz, nsz, al);
}

static void pb_free_(void *u, void *p, size_t sz, size_t al)
{
    PbAllocCtx_ *c = (PbAllocCtx_ *)u;
    c->inner->free(c->inner->user, p, sz, al);
}

static void pb_alloc_init_(PbAllocCtx_ *c, LnvAllocator *out)
{
    memset(c, 0, sizeof(*c));
    c->inner = lnv_default_allocator();
    c->fail_after = -1;
    *out = lnv_allocator_init();
    out->alloc = pb_alloc_;
    out->realloc = pb_realloc_;
    out->free = pb_free_;
    out->user = c;
}

typedef struct PbMemFile_ {
    const char *path;
    const char *data;
    size_t      len;
} PbMemFile_;

typedef struct PbMemFs_ {
    const PbMemFile_ *files;
    size_t            count;
} PbMemFs_;

typedef struct PbMemHandle_ {
    const char *data;
    size_t      len;
    size_t      pos;
} PbMemHandle_;

static LnvResult pb_fs_open_(void *u, const char *path, LnvFile **out)
{
    const PbMemFs_ *fs = (const PbMemFs_ *)u;
    size_t i;
    for (i = 0u; i < fs->count; ++i) {
        if (strcmp(fs->files[i].path, path) == 0) {
            PbMemHandle_ *h = (PbMemHandle_ *)malloc(sizeof(*h));
            if (h == NULL) return LNV_ERR_OUT_OF_MEMORY;
            h->data = fs->files[i].data;
            h->len = fs->files[i].len;
            h->pos = 0u;
            *out = (LnvFile *)h;
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult pb_fs_read_(void *u, LnvFile *f, void *buf, size_t n, size_t *got)
{
    PbMemHandle_ *h = (PbMemHandle_ *)f;
    size_t rem = h->len - h->pos;
    size_t take = n < rem ? n : rem;
    LNV_UNUSED(u);
    if (take > 0u) memcpy(buf, h->data + h->pos, take);
    h->pos += take;
    *got = take;
    return LNV_OK;
}

static LnvResult pb_fs_size_(void *u, LnvFile *f, uint64_t *out)
{
    PbMemHandle_ *h = (PbMemHandle_ *)f;
    LNV_UNUSED(u);
    *out = (uint64_t)h->len;
    return LNV_OK;
}

static void pb_fs_close_(void *u, LnvFile *f)
{
    LNV_UNUSED(u);
    free(f);
}

static void pb_setup_fs_(LnvFileSystem *mfs, PbMemFs_ *mctx, const PbMemFile_ *files, size_t count)
{
    mctx->files = files;
    mctx->count = count;
    *mfs = lnv_file_system_init();
    mfs->open_read = pb_fs_open_;
    mfs->read = pb_fs_read_;
    mfs->file_size = pb_fs_size_;
    mfs->close = pb_fs_close_;
    mfs->user = mctx;
}

static LnvValue pb_str_(const char *s)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = s;
    v.u.str.len = strlen(s);
    return v;
}

static LnvValue pb_i32_(int32_t x)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_INT32;
    v.u.i = x;
    return v;
}

static LnvValue pb_bool_(bool b)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BOOL;
    v.u.b = b;
    return v;
}

static LnvValue pb_color_(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_COLOR;
    v.u.color = lnv_color8(r, g, b, a);
    return v;
}

static void pb_step_(LnvUi *ui, int64_t time_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 640.0f;
    fi.height = 480.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static bool pb_text_eq_(LnvUi *ui, LnvNode n, const char *want)
{
    LnvValue v;
    size_t wl = strlen(want);
    if (lnv_node_is_null(n)) return false;
    if (lnv_node_get(ui, n, LNV_PROP_TEXT, &v) != LNV_OK) return false;
    return v.type == LNV_VALUE_STRING && v.u.str.len == wl &&
           (wl == 0u || (v.u.str.ptr != NULL && memcmp(v.u.str.ptr, want, wl) == 0));
}

typedef struct PbErrLog_ {
    uint32_t  count;
    LnvNode   last_node;
    LnvPropId last_prop;
    LnvResult last_err;
    char      last_msg[256];
} PbErrLog_;

static void pb_err_cb_(void *user, LnvNode node, LnvPropId prop, LnvResult err, const char *msg)
{
    PbErrLog_ *el = (PbErrLog_ *)user;
    el->count++;
    el->last_node = node;
    el->last_prop = prop;
    el->last_err = err;
    snprintf(el->last_msg, sizeof(el->last_msg), "%s", msg != NULL ? msg : "");
}

static LnvResult pb_tr_cb_(void *user, const char *key, const LnvValue *args, uint32_t argc, LnvStrBuf *out)
{
    const char *lang = *(const char *const *)user;
    uint32_t i;
    LnvResult r = lnv_strbuf_appendf(out, "%s:%s", lang, key);
    if (r != LNV_OK) return r;
    for (i = 0u; i < argc; ++i) {
        if (args[i].type == LNV_VALUE_STRING) {
            r = lnv_strbuf_appendf(out, "(%.*s)", (int)args[i].u.str.len,
                                   args[i].u.str.ptr != NULL ? args[i].u.str.ptr : "");
        } else if (args[i].type == LNV_VALUE_INT32) {
            r = lnv_strbuf_appendf(out, "(%d)", (int)args[i].u.i);
        } else if (args[i].type == LNV_VALUE_NONE) {
            r = lnv_strbuf_append_cstr(out, "(nil)");
        }
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static LnvResult pb_load_doc_(LnvContext *ctx, const char *lib_name, const char *lib_src,
                              const char *ui_src, LnvLayoutDoc **out_doc)
{
    PbMemFile_ files[1];
    PbMemFs_ mctx;
    LnvFileSystem mfs;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    if (lib_name != NULL && lib_src != NULL) {
        files[0].path = lib_name;
        files[0].data = lib_src;
        files[0].len = strlen(lib_src);
        pb_setup_fs_(&mfs, &mctx, files, 1u);
        ld.fs = &mfs;
    }
    return lnv_layout_load_text(ctx, ui_src, strlen(ui_src), &ld, out_doc, NULL);
}

/* ==== 1. Four-tier value source order + on_eval_error naming param + Enum/Flags deferral ===== */

static void test_pb_sources_and_errors(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Probe\";\n"
        "    params = {\n"
        "      a = { type = \"String\", default = \"def_a\" },\n"
        "      b = { type = \"String\", default = \"def_b\" },\n"
        "      c = \"String\",\n"
        "      num = { type = \"Int32\", default = 77 },\n"
        "      al = { type = \"Enum\", default = \"start\" }\n"
        "    };\n"
        "    { Column;\n"
        "      { Text; id = \"da\"; text = param \"a\"; };\n"
        "      { Text; id = \"db\"; text = param \"b\"; };\n"
        "      { Text; id = \"dc\"; text = param \"c\"; };\n"
        "      { Text; id = \"ea\"; text = bind \"if(param.a == nil, 'NIL', param.a)\"; };\n"
        "      { Text; id = \"eb\"; text = bind \"if(param.b == nil, 'NIL', param.b)\"; };\n"
        "      { Text; id = \"ec\"; text = bind \"if(param.c == nil, 'NIL', param.c)\"; };\n"
        "      { Text; id = \"dn\"; maxLines = param \"num\"; text = bind \"fmt('{0}', param.num)\"; };\n"
        "      { Text; id = \"dal\"; textAlign = param \"al\"; text = \"aligned\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { Probe; id = \"p\";\n"
        "    a = bind { \"m.a\", fallback = \"fb_a\" };\n"
        "    b = bind \"m.b\";\n"
        "    c = bind \"m.c\";\n"
        "    num = bind { \"m.num\", fallback = 42 };\n"
        "    al = bind \"m.al\";\n"
        "  };\n"
        "  { Probe; id = \"p_err\";\n"
        "    a = bind { \"1 / m.zero\", fallback = \"fb_div\" };\n"
        "    b = bind \"1 / m.zero\";\n"
        "    num = bind \"m.bad_num\";\n"
        "  };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    PbErrLog_ elog;
    LnvNode root, n;
    LnvValue v;

    memset(&elog, 0, sizeof(elog));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = pb_i32_(0); LNV_REQUIRE(lnv_store_set(st, "m.zero", &v) == LNV_OK);
    v = pb_str_("not_an_int"); LNV_REQUIRE(lnv_store_set(st, "m.bad_num", &v) == LNV_OK);
    v = pb_str_("center"); LNV_REQUIRE(lnv_store_set(st, "m.al", &v) == LNV_OK);

    LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
    idesc.model = lnv_store_model(st);
    idesc.on_eval_error = pb_err_cb_;
    idesc.user = &elog;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    pb_step_(ui, 16 * LNV_NS_PER_MS);
    root = lnv_layout_instance_root(inst);

    /* Tier 2 (fallback) when m.a missing; Tier 3 (default) when m.b missing; Tier 4 (keep as-is / nil) when m.c missing. */
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/da"), "fb_a"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/ea"), "fb_a"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/db"), "def_b"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/eb"), "def_b"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/dc"), ""));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/ec"), "NIL"));

    /* Enum param resolved lazily against Text.textAlign ("center" == LNV_TEXT_ALIGN_CENTER == 1). */
    n = lnv_ui_find(ui, root, "p/dal");
    LNV_REQUIRE(!lnv_node_is_null(n));
    LNV_CHECK_OK(lnv_node_get(ui, n, LNV_PROP_TEXT_ALIGN, &v));
    LNV_CHECK(v.type == LNV_VALUE_ENUM && v.u.bits == LNV_TEXT_ALIGN_CENTER);

    /* Eval error (div by zero) and type-coercion error ("not_an_int" -> Int32) both report param name and fall back! */
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p_err/da"), "fb_div"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p_err/db"), "def_b"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p_err/dn"), "77"));
    LNV_CHECK(elog.count >= 3u);
    LNV_CHECK(strstr(elog.last_msg, "num") != NULL || strstr(elog.last_msg, "b") != NULL ||
              strstr(elog.last_msg, "a") != NULL);

    /* Tier 1 (model value) overrides fallback/default; setting m.c then removing leaves direct p/dc keeping previous value. */
    v = pb_str_("live_a"); LNV_REQUIRE(lnv_store_set(st, "m.a", &v) == LNV_OK);
    v = pb_str_("live_b"); LNV_REQUIRE(lnv_store_set(st, "m.b", &v) == LNV_OK);
    v = pb_str_("live_c"); LNV_REQUIRE(lnv_store_set(st, "m.c", &v) == LNV_OK);
    v = pb_str_("end"); LNV_REQUIRE(lnv_store_set(st, "m.al", &v) == LNV_OK);
    pb_step_(ui, 32 * LNV_NS_PER_MS);

    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/da"), "live_a"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/ea"), "live_a"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/db"), "live_b"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/eb"), "live_b"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/dc"), "live_c"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/ec"), "live_c"));
    LNV_CHECK_OK(lnv_node_get(ui, n, LNV_PROP_TEXT_ALIGN, &v));
    LNV_CHECK(v.type == LNV_VALUE_ENUM && v.u.bits == LNV_TEXT_ALIGN_END);

    /* Explicit conversion error check with dedicated on_eval_error capture. */
    memset(&elog, 0, sizeof(elog));
    v = pb_str_("bad_again"); LNV_REQUIRE(lnv_store_set(st, "m.num", &v) == LNV_OK);
    pb_step_(ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK(elog.count >= 1u);
    LNV_CHECK(strstr(elog.last_msg, "num") != NULL);
    LNV_CHECK_EQ_U64(elog.last_node.id, lnv_ui_find(ui, root, "p/dn").id);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/dn"), "42"));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 2. All §2.3 usages + 3-level nested forwarding + nested scratch string preservation ==== */

static void test_pb_all_usages_three_levels(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Inner\";\n"
        "    params = { txt = \"String\", show = \"Bool\", fb = \"String\" };\n"
        "    { Column;\n"
        "      { Text; id = \"direct\"; text = param \"txt\"; };\n"
        "      { Text; id = \"expr\"; text = bind \"upper(outer_prefix) .. ':' .. param.txt .. ':' .. lower(outer_suffix)\"; };\n"
        "      { Text; id = \"tr_t\"; text = tr(\"lbl\", param \"txt\"); };\n"
        "      { Text; id = \"fb_t\"; text = bind { \"missing.path\", fallback = param \"fb\" }; };\n"
        "      { Text; id = \"wh_p\"; when = param \"show\"; text = \"SHOWN\"; };\n"
        "      { Text; id = \"wh_e\"; when = bind \"param.txt ~= ''\"; text = \"NONEMPTY\"; };\n"
        "    };\n"
        "  };\n"
        "  { Component; name = \"Mid\";\n"
        "    params = { txt = \"String\", show = \"Bool\", fb = \"String\" };\n"
        "    { Inner; txt = param \"txt\"; show = param \"show\"; fb = param \"fb\"; };\n"
        "  };\n"
        "  { Component; name = \"Outer\";\n"
        "    params = { txt = \"String\", show = \"Bool\", fb = \"String\" };\n"
        "    { Mid; txt = param \"txt\"; show = param \"show\"; fb = param \"fb\"; };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { Outer; id = \"o\";\n"
        "    txt = bind \"upper(user.first) .. '-' .. lower(user.last)\";\n"
        "    show = bind \"user.active\";\n"
        "    fb = bind \"user.fallback\";\n"
        "  };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    const char *lang = "en";
    LnvNode root;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = pb_str_("pre"); LNV_REQUIRE(lnv_store_set(st, "outer_prefix", &v) == LNV_OK);
    v = pb_str_("SUF"); LNV_REQUIRE(lnv_store_set(st, "outer_suffix", &v) == LNV_OK);
    v = pb_str_("Ada"); LNV_REQUIRE(lnv_store_set(st, "user.first", &v) == LNV_OK);
    v = pb_str_("LOVELACE"); LNV_REQUIRE(lnv_store_set(st, "user.last", &v) == LNV_OK);
    v = pb_bool_(false); LNV_REQUIRE(lnv_store_set(st, "user.active", &v) == LNV_OK);
    v = pb_str_("fb1"); LNV_REQUIRE(lnv_store_set(st, "user.fallback", &v) == LNV_OK);

    LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
    hooks.resolve_tr = pb_tr_cb_;
    hooks.user = &lang;
    idesc.model = lnv_store_model(st);
    idesc.hooks = &hooks;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    pb_step_(ui, 16 * LNV_NS_PER_MS);
    root = lnv_layout_instance_root(inst);

    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "o/direct"), "ADA-lovelace"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "o/expr"), "PRE:ADA-lovelace:suf"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "o/tr_t"), "en:lbl(ADA-lovelace)"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "o/fb_t"), "fb1"));
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, root, "o/wh_p")));
    LNV_CHECK(!lnv_node_is_null(lnv_ui_find(ui, root, "o/wh_e")));

    /* Update model and run ONE lnv_ui_update -> ALL usages across 3 layers update together! */
    v = pb_str_("Grace"); LNV_REQUIRE(lnv_store_set(st, "user.first", &v) == LNV_OK);
    v = pb_str_("HOPPER"); LNV_REQUIRE(lnv_store_set(st, "user.last", &v) == LNV_OK);
    v = pb_bool_(true); LNV_REQUIRE(lnv_store_set(st, "user.active", &v) == LNV_OK);
    v = pb_str_("fb2"); LNV_REQUIRE(lnv_store_set(st, "user.fallback", &v) == LNV_OK);
    pb_step_(ui, 32 * LNV_NS_PER_MS);

    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "o/direct"), "GRACE-hopper"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "o/expr"), "PRE:GRACE-hopper:suf"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "o/tr_t"), "en:lbl(GRACE-hopper)"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "o/fb_t"), "fb2"));
    LNV_CHECK(!lnv_node_is_null(lnv_ui_find(ui, root, "o/wh_p")));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 3. Glitch-free same-path consistency between direct bind and param bind ================ */

typedef struct PbGlitchSpy_ {
    LnvUi   *ui;
    LnvNode  both_node;
    uint32_t checks;
    bool     saw_mismatch;
} PbGlitchSpy_;

static void pb_glitch_watch_cb_(void *user, const char *path)
{
    PbGlitchSpy_ *sp = (PbGlitchSpy_ *)user;
    LnvValue v;
    LNV_UNUSED(path);
    if (lnv_node_is_null(sp->both_node)) return;
    if (lnv_node_get(sp->ui, sp->both_node, LNV_PROP_TEXT, &v) == LNV_OK && v.type == LNV_VALUE_STRING) {
        const char *sep = (v.u.str.ptr != NULL) ? (const char *)memchr(v.u.str.ptr, '=', v.u.str.len) : NULL;
        if (sep != NULL) {
            size_t l1 = (size_t)(sep - v.u.str.ptr);
            size_t l2 = v.u.str.len - l1 - 1u;
            sp->checks++;
            if (l1 != l2 || memcmp(v.u.str.ptr, sep + 1, l1) != 0) sp->saw_mismatch = true;
        }
    }
}

static void test_pb_glitch_free_same_path(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Pair\"; params = { v = \"String\" };\n"
        "    { Column;\n"
        "      { Text; id = \"via_param\"; text = param \"v\"; };\n"
        "      { Text; id = \"direct\"; text = bind \"shared.v\"; };\n"
        "      { Text; id = \"both\"; text = bind \"shared.v .. '=' .. param.v\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" }; { Pair; id = \"p\"; v = bind \"shared.v\"; }; }\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    PbGlitchSpy_ spy;
    uint64_t tok = 0u;
    LnvNode root;
    LnvValue v;

    memset(&spy, 0, sizeof(spy));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = pb_str_("v1"); LNV_REQUIRE(lnv_store_set(st, "shared.v", &v) == LNV_OK);

    LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
    idesc.model = lnv_store_model(st);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    pb_step_(ui, 16 * LNV_NS_PER_MS);
    root = lnv_layout_instance_root(inst);

    spy.ui = ui;
    spy.both_node = lnv_ui_find(ui, root, "p/both");
    LNV_REQUIRE(lnv_store_model(st)->vtbl->subscribe(lnv_store_model(st), "shared.v", pb_glitch_watch_cb_, &spy, &tok) == LNV_OK);
    LNV_CHECK(pb_text_eq_(ui, spy.both_node, "v1=v1"));

    v = pb_str_("v2"); LNV_REQUIRE(lnv_store_set(st, "shared.v", &v) == LNV_OK);
    pb_step_(ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/via_param"), "v2"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "p/direct"), "v2"));
    LNV_CHECK(pb_text_eq_(ui, spy.both_node, "v2=v2"));
    LNV_CHECK(spy.checks >= 1u && !spy.saw_mismatch);

    lnv_store_model(st)->vtbl->unsubscribe(lnv_store_model(st), tok);
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 4. Two-way write-back, 2-level forwarding, and read-only degradation =================== */

static void test_pb_twoway_and_readonly(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"InnerInput\"; params = { val = \"String\" };\n"
        "    { TextField; id = \"tf\"; text = param \"val\"; };\n"
        "  };\n"
        "  { Component; name = \"FormField\";\n"
        "    params = { label = \"String\", value = \"String\", error = { type = \"String\", default = \"\" } };\n"
        "    { Column;\n"
        "      { Text; id = \"lbl\"; text = param \"label\"; };\n"
        "      { InnerInput; id = \"in\"; val = param \"value\"; };\n"
        "      { Text; id = \"err\"; when = bind \"param.error ~= ''\"; text = param \"error\"; };\n"
        "    };\n"
        "  };\n"
        "  { Component; name = \"OneWayWrap\"; params = { value = \"String\" };\n"
        "    { Column; { InnerInput; id = \"ow_in\"; val = bind \"param.value\"; }; };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { FormField; id = \"ff\";\n"
        "    label = \"Email\";\n"
        "    value = bind { \"form.email\", mode = \"twoway\" };\n"
        "    error = bind \"form.err\";\n"
        "  };\n"
        "  { OneWayWrap; id = \"ow\"; value = bind { \"form.ro\", mode = \"twoway\" }; };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvNode root, tf, ow_tf;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = pb_str_("a@b.c"); LNV_REQUIRE(lnv_store_set(st, "form.email", &v) == LNV_OK);
    v = pb_str_(""); LNV_REQUIRE(lnv_store_set(st, "form.err", &v) == LNV_OK);
    v = pb_str_("orig"); LNV_REQUIRE(lnv_store_set(st, "form.ro", &v) == LNV_OK);

    LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
    idesc.model = lnv_store_model(st);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    pb_step_(ui, 16 * LNV_NS_PER_MS);
    root = lnv_layout_instance_root(inst);

    tf = lnv_ui_find(ui, root, "ff/in");
    ow_tf = lnv_ui_find(ui, root, "ow/ow_in");
    LNV_REQUIRE(!lnv_node_is_null(tf) && !lnv_node_is_null(ow_tf));
    LNV_CHECK(pb_text_eq_(ui, tf, "a@b.c"));
    LNV_CHECK(pb_text_eq_(ui, ow_tf, "orig"));
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, root, "ff/err")));

    /* Edit TextField inside 2-level forwarded twoway param -> writes back to form.email! */
    v = pb_str_("new@x.io");
    LNV_CHECK_OK(lnv_node_set(ui, tf, LNV_PROP_TEXT, &v));
    pb_step_(ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_store_get(st, "form.email", &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 8u && memcmp(v.u.str.ptr, "new@x.io", 8u) == 0);

    /* Edit TextField behind bind "param.value" -> one-way, does NOT write back to form.ro! */
    v = pb_str_("edited");
    LNV_CHECK_OK(lnv_node_set(ui, ow_tf, LNV_PROP_TEXT, &v));
    pb_step_(ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_store_get(st, "form.ro", &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 4u && memcmp(v.u.str.ptr, "orig", 4u) == 0);

    /* Model change propagates to error text's when + text. */
    v = pb_str_("Invalid email"); LNV_REQUIRE(lnv_store_set(st, "form.err", &v) == LNV_OK);
    pb_step_(ui, 64 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "ff/err"), "Invalid email"));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 5. onetime stays frozen, re-evaluates on when rebuild ================================== */

static void test_pb_onetime_and_rebuild(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Snap\"; params = { title = \"String\" };\n"
        "    { Text; id = \"t\"; text = param \"title\"; };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { Snap; id = \"s\"; when = bind \"show\"; title = bind { \"msg\", mode = \"onetime\" }; };\n"
        "}\n";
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
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = pb_bool_(true); LNV_REQUIRE(lnv_store_set(st, "show", &v) == LNV_OK);
    v = pb_str_("first"); LNV_REQUIRE(lnv_store_set(st, "msg", &v) == LNV_OK);

    LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
    idesc.model = lnv_store_model(st);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    pb_step_(ui, 16 * LNV_NS_PER_MS);
    root = lnv_layout_instance_root(inst);

    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "s"), "first"));
    /* Mutate msg -> onetime stays "first". */
    v = pb_str_("second"); LNV_REQUIRE(lnv_store_set(st, "msg", &v) == LNV_OK);
    pb_step_(ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "s"), "first"));

    /* Toggle when off then on -> rebuilds component and re-evaluates onetime to "second". */
    v = pb_bool_(false); LNV_REQUIRE(lnv_store_set(st, "show", &v) == LNV_OK);
    pb_step_(ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, root, "s")));

    v = pb_bool_(true); LNV_REQUIRE(lnv_store_set(st, "show", &v) == LNV_OK);
    pb_step_(ui, 64 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "s"), "second"));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 6. Repeat scoping (outer item vs inner template Repeat) + reorder/insert/delete ======== */

typedef struct PbRowSub_ {
    char              path[64];
    LnvModelChangedFn fn;
    void             *user;
    uint64_t          tok;
    bool              active;
} PbRowSub_;

typedef struct PbRowModel_ {
    LnvModel  base;
    struct {
        char id[16];
        char name[32];
    } rows[8];
    int32_t   count;
    PbRowSub_ subs[64];
    uint64_t  next_tok;
} PbRowModel_;

static LnvResult pb_rm_get_(LnvModel *m, const char *path, LnvValue *out)
{
    PbRowModel_ *rm = (PbRowModel_ *)m;
    int idx = -1;
    char field[32];
    memset(out, 0, sizeof(*out));
    if (strcmp(path, "rows.count") == 0) { *out = pb_i32_(rm->count); return LNV_OK; }
    if (strcmp(path, "tags.count") == 0) { *out = pb_i32_(2); return LNV_OK; }
    if (strcmp(path, "tags[0].tid") == 0) { *out = pb_str_("t0"); return LNV_OK; }
    if (strcmp(path, "tags[0].t") == 0) { *out = pb_str_("X"); return LNV_OK; }
    if (strcmp(path, "tags[1].tid") == 0) { *out = pb_str_("t1"); return LNV_OK; }
    if (strcmp(path, "tags[1].t") == 0) { *out = pb_str_("Y"); return LNV_OK; }
    if (sscanf(path, "rows[%d].%31s", &idx, field) == 2 && idx >= 0 && idx < rm->count) {
        if (strcmp(field, "id") == 0) { *out = pb_str_(rm->rows[idx].id); return LNV_OK; }
        if (strcmp(field, "name") == 0) { *out = pb_str_(rm->rows[idx].name); return LNV_OK; }
    }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult pb_rm_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_tok)
{
    PbRowModel_ *rm = (PbRowModel_ *)m;
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rm->subs); ++i) {
        if (!rm->subs[i].active) {
            rm->subs[i].active = true;
            snprintf(rm->subs[i].path, sizeof(rm->subs[i].path), "%s", path);
            rm->subs[i].fn = fn;
            rm->subs[i].user = user;
            rm->subs[i].tok = ++rm->next_tok;
            if (out_tok != NULL) *out_tok = rm->subs[i].tok;
            return LNV_OK;
        }
    }
    return LNV_ERR_LIMIT_EXCEEDED;
}

static void pb_rm_unsub_(LnvModel *m, uint64_t tok)
{
    PbRowModel_ *rm = (PbRowModel_ *)m;
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(rm->subs); ++i) {
        if (rm->subs[i].active && rm->subs[i].tok == tok) {
            rm->subs[i].active = false;
            return;
        }
    }
}

static void pb_rm_notify_(PbRowModel_ *rm, const char *path)
{
    size_t i;
    PbRowSub_ snap[64];
    memcpy(snap, rm->subs, sizeof(snap));
    for (i = 0u; i < LNV_ARRAY_COUNT(snap); ++i) {
        if (snap[i].active && strcmp(snap[i].path, path) == 0 && snap[i].fn != NULL) {
            snap[i].fn(snap[i].user, path);
        }
    }
}

static const LnvModelVtbl k_pb_rm_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl),
    pb_rm_get_,
    NULL,
    pb_rm_sub_,
    pb_rm_unsub_
};

static void test_pb_repeat_scoping_and_reorder(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"RowCard\"; params = { name = \"String\", idx = \"Int32\" };\n"
        "    { Column;\n"
        "      { Text; id = \"hdr\"; text = bind \"fmt('{0}:{1}', param.idx, param.name)\"; };\n"
        "      { Repeat; items = bind \"tags\"; key = \"tid\";\n"
        "        { Text; text = bind \"param.name .. '/' .. item.t .. '@' .. index\"; };\n"
        "      };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; id = \"root\"; uses = { \"res://lib.lnvl\" };\n"
        "  { Repeat; items = bind \"rows\"; key = \"id\";\n"
        "    { RowCard; name = bind \"item.name\"; idx = bind \"index\"; };\n"
        "  };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    PbRowModel_ rm;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvNode root, r0, r1, r2;

    memset(&rm, 0, sizeof(rm));
    rm.base.vtbl = &k_pb_rm_vtbl_;
    rm.count = 3;
    snprintf(rm.rows[0].id, sizeof(rm.rows[0].id), "a"); snprintf(rm.rows[0].name, sizeof(rm.rows[0].name), "Alpha");
    snprintf(rm.rows[1].id, sizeof(rm.rows[1].id), "b"); snprintf(rm.rows[1].name, sizeof(rm.rows[1].name), "Beta");
    snprintf(rm.rows[2].id, sizeof(rm.rows[2].id), "c"); snprintf(rm.rows[2].name, sizeof(rm.rows[2].name), "Gamma");

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
    idesc.model = &rm.base;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    pb_step_(ui, 16 * LNV_NS_PER_MS);
    root = lnv_layout_instance_root(inst);

    r0 = lnv_node_first_child(ui, root);
    r1 = lnv_node_next_sibling(ui, r0);
    r2 = lnv_node_next_sibling(ui, r1);
    LNV_REQUIRE(!lnv_node_is_null(r0) && !lnv_node_is_null(r1) && !lnv_node_is_null(r2));
    LNV_CHECK(pb_text_eq_(ui, lnv_node_first_child(ui, r0), "0:Alpha"));
    LNV_CHECK(pb_text_eq_(ui, lnv_node_next_sibling(ui, lnv_node_first_child(ui, r0)), "Alpha/X@0"));
    LNV_CHECK(pb_text_eq_(ui, lnv_node_first_child(ui, r2), "2:Gamma"));

    /* Atomic reorder [a, b, c] -> [c, a, b]: outer Repeat prefix/index updates cleanly, inner Repeat stays scoped. */
    snprintf(rm.rows[0].id, sizeof(rm.rows[0].id), "c"); snprintf(rm.rows[0].name, sizeof(rm.rows[0].name), "Gamma");
    snprintf(rm.rows[1].id, sizeof(rm.rows[1].id), "a"); snprintf(rm.rows[1].name, sizeof(rm.rows[1].name), "Alpha");
    snprintf(rm.rows[2].id, sizeof(rm.rows[2].id), "b"); snprintf(rm.rows[2].name, sizeof(rm.rows[2].name), "Beta");
    pb_rm_notify_(&rm, "rows");
    pb_step_(ui, 32 * LNV_NS_PER_MS);

    r0 = lnv_node_first_child(ui, root);
    r1 = lnv_node_next_sibling(ui, r0);
    r2 = lnv_node_next_sibling(ui, r1);
    LNV_REQUIRE(!lnv_node_is_null(r0) && !lnv_node_is_null(r1) && !lnv_node_is_null(r2));
    LNV_CHECK(pb_text_eq_(ui, lnv_node_first_child(ui, r0), "0:Gamma"));
    LNV_CHECK(pb_text_eq_(ui, lnv_node_first_child(ui, r1), "1:Alpha"));
    LNV_CHECK(pb_text_eq_(ui, lnv_node_next_sibling(ui, lnv_node_first_child(ui, r1)), "Alpha/X@0"));

    /* Targeted notify ONLY on rows[1].name (NOT rows): proves row + inner Repeat subscribe to new index! */
    snprintf(rm.rows[1].name, sizeof(rm.rows[1].name), "Alpha2");
    pb_rm_notify_(&rm, "rows[1].name");
    pb_step_(ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_node_first_child(ui, r0), "0:Gamma"));
    LNV_CHECK(pb_text_eq_(ui, lnv_node_first_child(ui, r1), "1:Alpha2"));
    LNV_CHECK(pb_text_eq_(ui, lnv_node_next_sibling(ui, lnv_node_first_child(ui, r1)), "Alpha2/X@0"));

    /* Atomic insert "d" at index 0 -> [d, c, a, b]. */
    rm.count = 4;
    snprintf(rm.rows[0].id, sizeof(rm.rows[0].id), "d"); snprintf(rm.rows[0].name, sizeof(rm.rows[0].name), "Delta");
    snprintf(rm.rows[1].id, sizeof(rm.rows[1].id), "c"); snprintf(rm.rows[1].name, sizeof(rm.rows[1].name), "Gamma");
    snprintf(rm.rows[2].id, sizeof(rm.rows[2].id), "a"); snprintf(rm.rows[2].name, sizeof(rm.rows[2].name), "Alpha2");
    snprintf(rm.rows[3].id, sizeof(rm.rows[3].id), "b"); snprintf(rm.rows[3].name, sizeof(rm.rows[3].name), "Beta");
    pb_rm_notify_(&rm, "rows");
    pb_step_(ui, 64 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 4u);
    r0 = lnv_node_first_child(ui, root);
    r1 = lnv_node_next_sibling(ui, r0);
    r2 = lnv_node_next_sibling(ui, r1);
    snprintf(rm.rows[2].name, sizeof(rm.rows[2].name), "Alpha3");
    pb_rm_notify_(&rm, "rows[2].name");
    pb_step_(ui, 80 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_node_first_child(ui, r2), "2:Alpha3"));
    LNV_CHECK(pb_text_eq_(ui, lnv_node_next_sibling(ui, lnv_node_first_child(ui, r2)), "Alpha3/X@0"));

    /* Atomic delete index 1 ("c"): [d, a, b]. */
    rm.count = 3;
    snprintf(rm.rows[1].id, sizeof(rm.rows[1].id), "a"); snprintf(rm.rows[1].name, sizeof(rm.rows[1].name), "Alpha3");
    snprintf(rm.rows[2].id, sizeof(rm.rows[2].id), "b"); snprintf(rm.rows[2].name, sizeof(rm.rows[2].name), "Beta");
    pb_rm_notify_(&rm, "rows");
    pb_step_(ui, 96 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 3u);
    r0 = lnv_node_first_child(ui, root);
    r1 = lnv_node_next_sibling(ui, r0);
    snprintf(rm.rows[1].name, sizeof(rm.rows[1].name), "Alpha4");
    pb_rm_notify_(&rm, "rows[1].name");
    pb_step_(ui, 112 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_node_first_child(ui, r1), "1:Alpha4"));
    LNV_CHECK(pb_text_eq_(ui, lnv_node_next_sibling(ui, lnv_node_first_child(ui, r1)), "Alpha4/X@0"));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 7. Component with bound params inside another component's default & named Slots ======== */

static void test_pb_inside_slot(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Badge\"; params = { text = \"String\" }; { Text; text = param \"text\"; }; };\n"
        "  { Component; name = \"Frame\";\n"
        "    { Column; { Slot; }; { Slot; name = \"foot\"; }; };\n"
        "  };\n"
        "  { Component; name = \"OuterFrame\";\n"
        "    { Frame; { Slot; }; { Slot; name = \"foot\"; }; };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { OuterFrame; id = \"of\";\n"
        "    { Badge; id = \"b_main\"; text = bind \"slot.main\"; };\n"
        "    { Badge; id = \"b_foot\"; slot = \"foot\"; text = bind \"slot.foot\"; };\n"
        "  };\n"
        "}\n";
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
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = pb_str_("M1"); LNV_REQUIRE(lnv_store_set(st, "slot.main", &v) == LNV_OK);
    v = pb_str_("F1"); LNV_REQUIRE(lnv_store_set(st, "slot.foot", &v) == LNV_OK);

    LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
    idesc.model = lnv_store_model(st);
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    pb_step_(ui, 16 * LNV_NS_PER_MS);
    root = lnv_layout_instance_root(inst);

    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "of/b_main"), "M1"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "of/b_foot"), "F1"));

    v = pb_str_("M2"); LNV_REQUIRE(lnv_store_set(st, "slot.main", &v) == LNV_OK);
    v = pb_str_("F2"); LNV_REQUIRE(lnv_store_set(st, "slot.foot", &v) == LNV_OK);
    pb_step_(ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "of/b_main"), "M2"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "of/b_foot"), "F2"));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 8. Shared limits: exponential nesting hits step/stack/string cap; >256 deps fails ====== */

typedef struct PbCountModel_ {
    LnvModel  base;
    LnvModel *inner;
    uint32_t  get_seed_calls;
} PbCountModel_;

static LnvResult pb_cm_get_(LnvModel *m, const char *path, LnvValue *out)
{
    PbCountModel_ *cm = (PbCountModel_ *)m;
    if (strcmp(path, "nseed") == 0) cm->get_seed_calls++;
    return cm->inner->vtbl->get(cm->inner, path, out);
}

static LnvResult pb_cm_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_tok)
{
    PbCountModel_ *cm = (PbCountModel_ *)m;
    return cm->inner->vtbl->subscribe(cm->inner, path, fn, user, out_tok);
}

static void pb_cm_unsub_(LnvModel *m, uint64_t tok)
{
    PbCountModel_ *cm = (PbCountModel_ *)m;
    cm->inner->vtbl->unsubscribe(cm->inner, tok);
}

static const LnvModelVtbl k_pb_cm_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl),
    pb_cm_get_,
    NULL,
    pb_cm_sub_,
    pb_cm_unsub_
};

static void test_pb_limits(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    PbErrLog_ elog;
    LnvStrBuf lib, ui_s;
    LnvValue v;
    int i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = pb_str_("x"); LNV_REQUIRE(lnv_store_set(st, "seed", &v) == LNV_OK);

    /* Part A: 18-level exponential doubling (a = bind "param.a .. param.a") hits shared VM budget cleanly! */
    lnv_strbuf_init(&lib, lnv_default_allocator());
    LNV_REQUIRE(lnv_strbuf_append_cstr(&lib, "--! lnvl 1\n{ Library;\n") == LNV_OK);
    LNV_REQUIRE(lnv_strbuf_append_cstr(&lib,
        "  { Component; name = \"L0\"; params = { a = \"String\" }; { Text; id = \"t\"; text = bind \"param.a .. param.a\"; }; };\n") == LNV_OK);
    for (i = 1; i <= 18; ++i) {
        LNV_REQUIRE(lnv_strbuf_appendf(&lib,
            "  { Component; name = \"L%d\"; params = { a = \"String\" }; { L%d; a = bind \"param.a .. param.a\"; }; };\n",
            i, i - 1) == LNV_OK);
    }
    LNV_REQUIRE(lnv_strbuf_append_cstr(&lib, "}\n") == LNV_OK);
    lnv_strbuf_init(&ui_s, lnv_default_allocator());
    LNV_REQUIRE(lnv_strbuf_append_cstr(&ui_s,
        "--! lnvl 1\n{ Column; uses = { \"res://exp.lnvl\" }; { L18; a = bind \"seed\"; }; }\n") == LNV_OK);

    memset(&elog, 0, sizeof(elog));
    LNV_REQUIRE(pb_load_doc_(ctx, "exp.lnvl", lnv_strbuf_cstr(&lib), lnv_strbuf_cstr(&ui_s), &doc) == LNV_OK);
    idesc.model = lnv_store_model(st);
    idesc.on_eval_error = pb_err_cb_;
    idesc.user = &elog;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    pb_step_(ui, 16 * LNV_NS_PER_MS);
    LNV_CHECK(elog.count >= 1u);
    LNV_CHECK_EQ_INT(elog.last_err, LNV_ERR_LIMIT_EXCEEDED);
    lnv_layout_instance_destroy(inst);
    inst = NULL;
    lnv_layout_doc_release(doc);
    doc = NULL;
    lnv_strbuf_destroy(&lib);
    lnv_strbuf_destroy(&ui_s);

    /* Part B: >256 unique dependencies collected across component params -> LNV_ERR_LIMIT_EXCEEDED naming component! */
    lnv_strbuf_init(&lib, lnv_default_allocator());
    LNV_REQUIRE(lnv_strbuf_append_cstr(&lib, "--! lnvl 1\n{ Library;\n  { Component; name = \"HugeDeps\"; params = { ") == LNV_OK);
    for (i = 0; i < 20; ++i) {
        LNV_REQUIRE(lnv_strbuf_appendf(&lib, "%sp%d = \"Int32\"", i > 0 ? ", " : "", i) == LNV_OK);
    }
    LNV_REQUIRE(lnv_strbuf_append_cstr(&lib, " }; { Text; text = bind \"") == LNV_OK);
    for (i = 0; i < 20; ++i) {
        LNV_REQUIRE(lnv_strbuf_appendf(&lib, "%sparam.p%d", i > 0 ? " + " : "", i) == LNV_OK);
    }
    LNV_REQUIRE(lnv_strbuf_append_cstr(&lib, "\"; }; };\n}\n") == LNV_OK);

    lnv_strbuf_init(&ui_s, lnv_default_allocator());
    LNV_REQUIRE(lnv_strbuf_append_cstr(&ui_s, "--! lnvl 1\n{ Column; uses = { \"res://deps.lnvl\" }; { HugeDeps; ") == LNV_OK);
    for (i = 0; i < 20; ++i) {
        int j;
        LNV_REQUIRE(lnv_strbuf_appendf(&ui_s, "p%d = bind \"", i) == LNV_OK);
        for (j = 0; j < 14; ++j) {
            LNV_REQUIRE(lnv_strbuf_appendf(&ui_s, "%sk%d", j > 0 ? " + " : "", i * 14 + j) == LNV_OK);
        }
        LNV_REQUIRE(lnv_strbuf_append_cstr(&ui_s, "\"; ") == LNV_OK);
    }
    LNV_REQUIRE(lnv_strbuf_append_cstr(&ui_s, "}; }\n") == LNV_OK);

    LNV_REQUIRE(pb_load_doc_(ctx, "deps.lnvl", lnv_strbuf_cstr(&lib), lnv_strbuf_cstr(&ui_s), &doc) == LNV_OK);
    {
        LnvResult r = lnv_layout_instantiate(ui, doc, &idesc, &inst);
        const char *lerr = lnv_context_last_error(ctx);
        LNV_CHECK_EQ_INT(r, LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(inst == NULL);
        LNV_CHECK(lerr != NULL && strstr(lerr, "HugeDeps") != NULL);
    }
    lnv_layout_doc_release(doc);
    lnv_strbuf_destroy(&lib);
    lnv_strbuf_destroy(&ui_s);

    /* Part C: RFC-0044 §7 #8 — 20-level `b = param.b + param.b` yields 2^20 * seed and queries model ONCE! */
    {
        PbCountModel_ cm;
        LnvLayoutDoc *cdoc = NULL;
        LnvLayoutInstance *cinst = NULL;
        LnvLayoutInstantiateDesc cdesc = lnv_layout_instantiate_desc_default();
        LnvNode root;

        memset(&cm, 0, sizeof(cm));
        cm.base.vtbl = &k_pb_cm_vtbl_;
        cm.inner = lnv_store_model(st);
        v = pb_i32_(1); LNV_REQUIRE(lnv_store_set(st, "nseed", &v) == LNV_OK);

        lnv_strbuf_init(&lib, lnv_default_allocator());
        LNV_REQUIRE(lnv_strbuf_append_cstr(&lib, "--! lnvl 1\n{ Library;\n") == LNV_OK);
        LNV_REQUIRE(lnv_strbuf_append_cstr(&lib,
            "  { Component; name = \"N0\"; params = { b = \"Int32\" }; { Text; id = \"t\"; text = bind \"fmt('{0}', param.b + param.b)\"; }; };\n") == LNV_OK);
        for (i = 1; i < 20; ++i) {
            LNV_REQUIRE(lnv_strbuf_appendf(&lib,
                "  { Component; name = \"N%d\"; params = { b = \"Int32\" }; { N%d; b = bind \"param.b + param.b\"; }; };\n",
                i, i - 1) == LNV_OK);
        }
        LNV_REQUIRE(lnv_strbuf_append_cstr(&lib, "}\n") == LNV_OK);
        lnv_strbuf_init(&ui_s, lnv_default_allocator());
        LNV_REQUIRE(lnv_strbuf_append_cstr(&ui_s,
            "--! lnvl 1\n{ Column; uses = { \"res://dbl.lnvl\" }; { N19; id = \"n\"; b = bind \"nseed\"; }; }\n") == LNV_OK);

        LNV_REQUIRE(pb_load_doc_(ctx, "dbl.lnvl", lnv_strbuf_cstr(&lib), lnv_strbuf_cstr(&ui_s), &cdoc) == LNV_OK);
        cdesc.model = &cm.base;
        LNV_REQUIRE(lnv_layout_instantiate(ui, cdoc, &cdesc, &cinst) == LNV_OK);
        pb_step_(ui, 32 * LNV_NS_PER_MS);
        root = lnv_layout_instance_root(cinst);
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "n"), "1048576"));
        LNV_CHECK_EQ_U64(cm.get_seed_calls, 1u);

        cm.get_seed_calls = 0u;
        v = pb_i32_(3); LNV_REQUIRE(lnv_store_set(st, "nseed", &v) == LNV_OK);
        pb_step_(ui, 48 * LNV_NS_PER_MS);
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "n"), "3145728"));
        LNV_CHECK_EQ_U64(cm.get_seed_calls, 1u);

        lnv_layout_instance_destroy(cinst);
        lnv_layout_doc_release(cdoc);
        lnv_strbuf_destroy(&lib);
        lnv_strbuf_destroy(&ui_s);
    }

    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 9. Hot reload: random transitions equal fresh build + preserves TextField/ScrollView === */

static void test_pb_hot_reload_equivalence_and_state(void)
{
    static const char k_lib_v1[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Box\";\n"
        "    params = { label = { type = \"String\", default = \"D1\" }, val = { type = \"String\", default = \"V1\" } };\n"
        "    { Column; id = \"col\";\n"
        "      { Text; id = \"lbl\"; text = param \"label\"; };\n"
        "      { TextField; id = \"tf\"; text = param \"val\"; };\n"
        "      { ScrollView; id = \"sv\"; width = 120; height = 40; { Panel; height = 200; }; };\n"
        "      { Slot; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_lib_v2[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Box\";\n"
        "    params = { label = { type = \"String\", default = \"D2\" }, val = { type = \"String\", default = \"V2\" } };\n"
        "    { Column; id = \"col\";\n"
        "      { Text; id = \"lbl\"; text = param \"label\"; };\n"
        "      { TextField; id = \"tf\"; text = param \"val\"; };\n"
        "      { ScrollView; id = \"sv\"; width = 120; height = 40; { Panel; height = 200; }; };\n"
        "      { Slot; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char *const k_variants[6] = {
        /* 0: const label, const val */
        "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" }; { Box; id = \"b\"; label = \"ConstL\"; val = \"ConstV\"; { Text; id = \"sl\"; text = \"S0\"; }; }; }\n",
        /* 1: oneway label, twoway val */
        "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" }; { Box; id = \"b\"; label = bind \"m.l1\"; val = bind { \"m.v1\", mode = \"twoway\" }; { Text; id = \"sl\"; text = bind \"m.sl\"; }; }; }\n",
        /* 2: different paths + fallback */
        "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" }; { Box; id = \"b\"; label = bind { \"m.missing\", fallback = \"FB\" }; val = bind \"m.v2\"; { Text; id = \"sl\"; text = \"S2\"; }; }; }\n",
        /* 3: onetime label, default val */
        "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" }; { Box; id = \"b\"; label = bind { \"m.l1\", mode = \"onetime\" }; { Text; id = \"sl\"; text = \"S3\"; }; }; }\n",
        /* 4: back to const label, twoway v1 */
        "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" }; { Box; id = \"b\"; label = \"Back\"; val = bind { \"m.v1\", mode = \"twoway\" }; { Text; id = \"sl\"; text = \"S4\"; }; }; }\n",
        /* 5: omitted both -> defaults */
        "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" }; { Box; id = \"b\"; { Text; id = \"sl\"; text = \"S5\"; }; }; }\n",
    };
    LnvContext *ctx = NULL;
    LnvUi *ui_patch = NULL, *ui_fresh = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *docs[6];
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvNode sv_node, tf_node;
    LnvValue v;
    int seq[10] = { 1, 2, 0, 3, 5, 4, 1, 5, 2, 0 };
    int step;

    memset(docs, 0, sizeof(docs));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui_patch) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui_fresh) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui_patch, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui_fresh, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = pb_str_("L1"); LNV_REQUIRE(lnv_store_set(st, "m.l1", &v) == LNV_OK);
    v = pb_str_("V1m"); LNV_REQUIRE(lnv_store_set(st, "m.v1", &v) == LNV_OK);
    v = pb_str_("V2m"); LNV_REQUIRE(lnv_store_set(st, "m.v2", &v) == LNV_OK);
    v = pb_str_("SLm"); LNV_REQUIRE(lnv_store_set(st, "m.sl", &v) == LNV_OK);

    for (step = 0; step < 6; ++step) {
        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", (step & 1) ? k_lib_v2 : k_lib_v1, k_variants[step], &docs[step]) == LNV_OK);
    }

    idesc.model = lnv_store_model(st);
    LNV_REQUIRE(lnv_layout_instantiate(ui_patch, docs[0], &idesc, &inst) == LNV_OK);
    pb_step_(ui_patch, 16 * LNV_NS_PER_MS);
    sv_node = lnv_ui_find(ui_patch, lnv_layout_instance_root(inst), "b/sv");
    tf_node = lnv_ui_find(ui_patch, lnv_layout_instance_root(inst), "b/tf");
    LNV_REQUIRE(!lnv_node_is_null(sv_node) && !lnv_node_is_null(tf_node));

    /* Scroll the ScrollView inside Box and focus TextField; hot-reload must preserve widget identity & scrollOffset! */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(0.0f, 35.0f);
    LNV_CHECK_OK(lnv_node_set(ui_patch, sv_node, LNV_PROP_SCROLL_OFFSET, &v));
    pb_step_(ui_patch, 32 * LNV_NS_PER_MS);

    for (step = 0; step < 10; ++step) {
        int vi = seq[step];
        LnvLayoutInstance *fresh = NULL;
        LnvNode pr, fr, p_sv, p_tf;
        LnvValue pv, fv;
        LNV_CHECK_OK(lnv_layout_apply_patch(inst, docs[vi], NULL));
        pb_step_(ui_patch, (int64_t)(step + 3) * 16 * LNV_NS_PER_MS);

        LNV_REQUIRE(lnv_layout_instantiate(ui_fresh, docs[vi], &idesc, &fresh) == LNV_OK);
        pb_step_(ui_fresh, (int64_t)(step + 3) * 16 * LNV_NS_PER_MS);

        pr = lnv_layout_instance_root(inst);
        fr = lnv_layout_instance_root(fresh);
        p_sv = lnv_ui_find(ui_patch, pr, "b/sv");
        p_tf = lnv_ui_find(ui_patch, pr, "b/tf");
        LNV_CHECK_EQ_U64(p_sv.id, sv_node.id);
        LNV_CHECK_EQ_U64(p_tf.id, tf_node.id);
        LNV_CHECK_OK(lnv_node_get(ui_patch, p_sv, LNV_PROP_SCROLL_OFFSET, &pv));
        LNV_CHECK(pv.type == LNV_VALUE_POINT && fabsf(pv.u.vec2.y - 35.0f) < 0.5f);

        /* Compare lbl, tf, sl text against fresh instance! */
        {
            static const char *const k_paths[3] = { "b/lbl", "b/tf", "b/sl" };
            int pi;
            for (pi = 0; pi < 3; ++pi) {
                LnvNode pn = lnv_ui_find(ui_patch, pr, k_paths[pi]);
                LnvNode fn = lnv_ui_find(ui_fresh, fr, k_paths[pi]);
                LNV_REQUIRE(!lnv_node_is_null(pn) && !lnv_node_is_null(fn));
                LNV_CHECK_OK(lnv_node_get(ui_patch, pn, LNV_PROP_TEXT, &pv));
                LNV_CHECK_OK(lnv_node_get(ui_fresh, fn, LNV_PROP_TEXT, &fv));
                LNV_CHECK(pv.type == fv.type && pv.u.str.len == fv.u.str.len &&
                          (pv.u.str.len == 0u || memcmp(pv.u.str.ptr, fv.u.str.ptr, pv.u.str.len) == 0));
            }
        }
        lnv_layout_instance_destroy(fresh);
    }

    lnv_layout_instance_destroy(inst);
    for (step = 0; step < 6; ++step) lnv_layout_doc_release(docs[step]);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui_fresh);
    lnv_ui_destroy(ui_patch);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 10. Retranslate (tr in fallback/default/onetime) + set_model (s2 & NULL) =============== */

static void test_pb_retranslate_and_set_model(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Card\";\n"
        "    params = {\n"
        "      a = { type = \"String\", default = tr(\"def.a\") },\n"
        "      b = { type = \"String\", default = tr(\"def.b\") },\n"
        "      ot = { type = \"String\", default = tr(\"def.ot\") }\n"
        "    };\n"
        "    { Column;\n"
        "      { Text; id = \"ta\"; text = param \"a\"; };\n"
        "      { TextField; id = \"tb\"; text = param \"b\"; };\n"
        "      { Text; id = \"tot\"; text = param \"ot\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { Card; id = \"c\";\n"
        "    a = bind { \"m.a\", fallback = tr(\"fb.a\") };\n"
        "    b = bind { \"m.b\", mode = \"twoway\" };\n"
        "    ot = bind { \"m.ot\", mode = \"onetime\", fallback = tr(\"fb.ot\") };\n"
        "  };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *s1 = NULL, *s2 = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    const char *lang = "en";
    LnvNode root;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &s1) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &s2) == LNV_OK);
    v = pb_str_("s1_b"); LNV_REQUIRE(lnv_store_set(s1, "m.b", &v) == LNV_OK);
    v = pb_str_("s2_a"); LNV_REQUIRE(lnv_store_set(s2, "m.a", &v) == LNV_OK);
    v = pb_str_("s2_b"); LNV_REQUIRE(lnv_store_set(s2, "m.b", &v) == LNV_OK);

    LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
    hooks.resolve_tr = pb_tr_cb_;
    hooks.user = &lang;
    idesc.model = lnv_store_model(s1);
    idesc.hooks = &hooks;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    pb_step_(ui, 16 * LNV_NS_PER_MS);
    root = lnv_layout_instance_root(inst);

    /* m.a and m.ot missing in s1 -> fallbacks tr("fb.a") and tr("fb.ot"). */
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/ta"), "en:fb.a"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/tb"), "s1_b"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/tot"), "en:fb.ot"));

    /* Retranslate -> both fallback tr() and onetime fallback tr() update to "de"! */
    lang = "de";
    LNV_CHECK_OK(lnv_layout_instance_retranslate(inst));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/ta"), "de:fb.a"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/tot"), "de:fb.ot"));

    /* set_model(s2) -> re-subscribes and pulls s2_a / s2_b. */
    LNV_CHECK_OK(lnv_layout_instance_set_model(inst, lnv_store_model(s2)));
    pb_step_(ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/ta"), "s2_a"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/tb"), "s2_b"));
    v = pb_str_("s2_a2"); LNV_REQUIRE(lnv_store_set(s2, "m.a", &v) == LNV_OK);
    pb_step_(ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/ta"), "s2_a2"));

    /* set_model(NULL) -> a falls back to tr("fb.a"), b falls back to param default tr("def.b")! */
    LNV_CHECK_OK(lnv_layout_instance_set_model(inst, NULL));
    pb_step_(ui, 64 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/ta"), "de:fb.a"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/tb"), "de:def.b"));

    /* Retranslate while model is NULL updates both fallback and default tr()! */
    lang = "ja";
    LNV_CHECK_OK(lnv_layout_instance_retranslate(inst));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/ta"), "ja:fb.a"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/tb"), "ja:def.b"));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(s2);
    lnv_store_destroy(s1);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 11. OOM sweep during instantiate & patch: zero leaks and clean recovery ================ */

static void test_pb_oom_sweep(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"C\"; params = { t = \"String\", s = \"Bool\" };\n"
        "    { Column;\n"
        "      { TextField; id = \"tf\"; text = param \"t\"; };\n"
        "      { Text; id = \"e\"; when = param \"s\"; text = bind \"fmt('[{0}]', param.t)\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" }; { C; id = \"c\"; t = bind { \"m.t\", mode = \"twoway\" }; s = bind \"m.s\"; }; }\n";
    PbAllocCtx_ ta;
    LnvAllocator al;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL, *sctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvValue v;
    int64_t at;

    pb_alloc_init_(&ta, &al);
    LNV_REQUIRE(lnv_context_create(&cd, &sctx) == LNV_OK);
    cd.allocator = &al;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(sctx, NULL, &st) == LNV_OK);
    v = pb_str_("ok"); LNV_REQUIRE(lnv_store_set(st, "m.t", &v) == LNV_OK);
    v = pb_bool_(true); LNV_REQUIRE(lnv_store_set(st, "m.s", &v) == LNV_OK);
    LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
    idesc.model = lnv_store_model(st);

    for (at = 0; at < 120; ++at) {
        LnvLayoutInstance *inst = NULL;
        LnvResult r;
        ta.fail_after = at;
        ta.failed = false;
        r = lnv_layout_instantiate(ui, doc, &idesc, &inst);
        ta.fail_after = -1;
        if (r == LNV_OK) {
            LNV_REQUIRE(inst != NULL);
            LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, lnv_layout_instance_root(inst), "c/e"), "[ok]"));
            lnv_layout_instance_destroy(inst);
            if (!ta.failed) break;
        } else {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(inst == NULL);
        }
    }
    LNV_CHECK(at > 5 && at < 120);

    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    lnv_store_destroy(st);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(sctx), 0u);
    lnv_context_destroy(sctx);
}

static bool pb_res_exists_(void *user, const char *rel_path)
{
    const PbMemFile_ *f = (const PbMemFile_ *)user;
    return rel_path != NULL && strcmp(rel_path, f->path) == 0;
}

static LnvResult pb_res_read_all_(void *user, const char *rel_path, const LnvAllocator *alloc,
                                  char **out_utf8, size_t *out_len)
{
    const PbMemFile_ *f = (const PbMemFile_ *)user;
    char *buf;
    if (rel_path == NULL || strcmp(rel_path, f->path) != 0) return LNV_ERR_NOT_FOUND;
    buf = (char *)lnv_alloc(alloc, f->len + 1u, 1u);
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(buf, f->data, f->len);
    buf[f->len] = '\0';
    *out_utf8 = buf;
    *out_len = f->len;
    return LNV_OK;
}

/* ==== 12. Compiled .lnvlb binary executes bound params identically =========================== */

static void test_pb_binary_lnvlb_equivalence(void)
{
    static const char k_src[] =
        "--! lnvl 1\n"
        "{ Column;\n"
        "  uses = { \"res://lib.lnvl\" };\n"
        "  { Field; id = \"f\"; v = bind { \"m.v\", mode = \"twoway\", fallback = \"fb\" }; show = bind \"m.show\"; };\n"
        "}\n";
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Field\"; params = { v = \"String\", show = \"Bool\" };\n"
        "    { Column;\n"
        "      { TextField; id = \"tf\"; text = param \"v\"; };\n"
        "      { Text; id = \"p\"; when = param \"show\"; text = bind \"upper(param.v)\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *tdoc = NULL, *bdoc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    uint8_t *bin = NULL;
    size_t bin_len = 0u;
    LnvNode root;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = pb_str_("abc"); LNV_REQUIRE(lnv_store_set(st, "m.v", &v) == LNV_OK);
    v = pb_bool_(true); LNV_REQUIRE(lnv_store_set(st, "m.show", &v) == LNV_OK);

    /* Compile via lnvl_parse + lnvl_sema_analyze + lnvl_binary_encode -> lnv_layout_load_binary. */
    {
        const LnvAllocator *al = lnv_default_allocator();
        PbMemFile_ file = { "lib.lnvl", k_lib, strlen(k_lib) };
        LnvlSemaResResolver rr;
        LnvlCst *cst = NULL;
        LnvlSemaDoc *sdoc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvlSemaOptions sopts;
        memset(&rr, 0, sizeof(rr));
        rr.user = &file;
        rr.exists = pb_res_exists_;
        rr.read_all = pb_res_read_all_;
        memset(&sopts, 0, sizeof(sopts));
        sopts.res_resolver = &rr;
        LNV_REQUIRE(lnvl_parse(al, k_src, strlen(k_src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
        LNV_REQUIRE(lnvl_sema_analyze(al, cst, &sopts, &sdoc, &diags) == LNV_OK);
        lnvl_sema_diag_list_destroy(diags);
        lnvl_cst_destroy(cst);
        LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
        lnvl_sema_doc_destroy(sdoc);
        LNV_REQUIRE(lnv_layout_load_binary(ctx, bin, bin_len, NULL, &bdoc, NULL) == LNV_OK);
        lnv_free(al, bin, bin_len, 1u);
    }
    (void)tdoc;

    idesc.model = lnv_store_model(st);
    LNV_REQUIRE(lnv_layout_instantiate(ui, bdoc, &idesc, &inst) == LNV_OK);
    pb_step_(ui, 16 * LNV_NS_PER_MS);
    root = lnv_layout_instance_root(inst);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "f/tf"), "abc"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "f/p"), "ABC"));

    /* Two-way edit through .lnvlb instance updates model and upper(param.v)! */
    v = pb_str_("xyz");
    LNV_CHECK_OK(lnv_node_set(ui, lnv_ui_find(ui, root, "f/tf"), LNV_PROP_TEXT, &v));
    pb_step_(ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "f/p"), "XYZ"));
    LNV_CHECK_OK(lnv_store_get(st, "m.v", &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 3u && memcmp(v.u.str.ptr, "xyz", 3u) == 0);

    v = pb_bool_(false); LNV_REQUIRE(lnv_store_set(st, "m.show", &v) == LNV_OK);
    pb_step_(ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, root, "f/p")));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(bdoc);
    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 13. Inline style bound params: normal + :hover, coalesced rebuild, OOM keeps old, Repeat */

static bool pb_bg_rgb_(LnvUi *ui, LnvNode n, uint8_t r, uint8_t g, uint8_t b)
{
    LnvValue v;
    if (lnv_node_get(ui, n, LNV_PROP_BACKGROUND, &v) != LNV_OK) return false;
    if (v.type == LNV_VALUE_BRUSH) return v.u.brush.color.r == r && v.u.brush.color.g == g && v.u.brush.color.b == b;
    if (v.type == LNV_VALUE_COLOR) return v.u.color.r == r && v.u.color.g == g && v.u.color.b == b;
    return false;
}

static void test_pb_inline_style_reactive(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Swatch\";\n"
        "    params = { bg = { type = \"Color\", default = \"#112233\" }, hbg = { type = \"Color\", default = \"#445566\" } };\n"
        "    { Panel; id = \"box\"; width = 40; height = 20;\n"
        "      style = style {\n"
        "        background = param \"bg\";\n"
        "        [\":hover\"] = { background = param \"hbg\"; };\n"
        "      };\n"
        "    };\n"
        "  };\n"
        "  { Component; name = \"SwatchNoDef\";\n"
        "    params = { bg = \"Color\" };\n"
        "    { Panel; id = \"box\"; width = 40; height = 20; style = style { background = param \"bg\"; }; };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { Swatch; id = \"sw\"; bg = bind \"s.bg\"; hbg = bind \"s.hbg\"; };\n"
        "  { SwatchNoDef; id = \"sw_bad\"; bg = bind \"s.bad\"; };\n"
        "  { Repeat; items = bind \"rows\"; key = \"id\";\n"
        "    { Swatch; bg = bind \"item.bg\"; hbg = bind \"item.hbg\"; };\n"
        "  };\n"
        "}\n";
    PbAllocCtx_ ta;
    LnvAllocator al;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL, *sctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    PbErrLog_ elog;
    LnvNode root, sw, sw_bad, r0, r1;
    LnvValue v;

    memset(&elog, 0, sizeof(elog));
    pb_alloc_init_(&ta, &al);
    LNV_REQUIRE(lnv_context_create(&cd, &sctx) == LNV_OK);
    cd.allocator = &al;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(sctx, NULL, &st) == LNV_OK);

    /* Test both LNV_VALUE_COLOR and "#rrggbb" string values in store! */
    v = pb_color_(0xAAu, 0x10u, 0x20u, 0xFFu); LNV_REQUIRE(lnv_store_set(st, "s.bg", &v) == LNV_OK);
    v = pb_str_("#bb3040"); LNV_REQUIRE(lnv_store_set(st, "s.hbg", &v) == LNV_OK);
    v = pb_color_(0x22u, 0x66u, 0xAAu, 0xFFu); LNV_REQUIRE(lnv_store_set(st, "s.bad", &v) == LNV_OK);
    v = pb_i32_(2); LNV_REQUIRE(lnv_store_set(st, "rows.count", &v) == LNV_OK);
    v = pb_str_("r0"); LNV_REQUIRE(lnv_store_set(st, "rows[0].id", &v) == LNV_OK);
    v = pb_color_(0x10u, 0x20u, 0x30u, 0xFFu); LNV_REQUIRE(lnv_store_set(st, "rows[0].bg", &v) == LNV_OK);
    v = pb_color_(0x11u, 0x22u, 0x33u, 0xFFu); LNV_REQUIRE(lnv_store_set(st, "rows[0].hbg", &v) == LNV_OK);
    v = pb_str_("r1"); LNV_REQUIRE(lnv_store_set(st, "rows[1].id", &v) == LNV_OK);
    v = pb_color_(0x40u, 0x50u, 0x60u, 0xFFu); LNV_REQUIRE(lnv_store_set(st, "rows[1].bg", &v) == LNV_OK);
    v = pb_color_(0x44u, 0x55u, 0x66u, 0xFFu); LNV_REQUIRE(lnv_store_set(st, "rows[1].hbg", &v) == LNV_OK);

    LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
    idesc.model = lnv_store_model(st);
    idesc.on_eval_error = pb_err_cb_;
    idesc.user = &elog;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    pb_step_(ui, 16 * LNV_NS_PER_MS);
    root = lnv_layout_instance_root(inst);

    sw = lnv_ui_find(ui, root, "sw");
    sw_bad = lnv_ui_find(ui, root, "sw_bad");
    r0 = lnv_node_next_sibling(ui, sw_bad);
    r1 = lnv_node_next_sibling(ui, r0);
    LNV_REQUIRE(!lnv_node_is_null(sw) && !lnv_node_is_null(sw_bad) && !lnv_node_is_null(r0) && !lnv_node_is_null(r1));
    LNV_CHECK(pb_bg_rgb_(ui, sw, 0xAAu, 0x10u, 0x20u));
    LNV_CHECK(pb_bg_rgb_(ui, sw_bad, 0x22u, 0x66u, 0xAAu));
    LNV_CHECK(pb_bg_rgb_(ui, r0, 0x10u, 0x20u, 0x30u));
    LNV_CHECK(pb_bg_rgb_(ui, r1, 0x40u, 0x50u, 0x60u));

    /* Hover sw via pointer move -> sees hbg (#bb3040). */
    {
        LnvEvent pev;
        memset(&pev, 0, sizeof(pev));
        pev.type = LNV_EVENT_POINTER_MOVE;
        pev.timestamp_ns = 32 * LNV_NS_PER_MS;
        pev.u.pointer.pointer_id = 1u;
        pev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
        pev.u.pointer.button = LNV_BUTTON_NONE;
        pev.u.pointer.x = 10.0f;
        pev.u.pointer.y = 10.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &pev));
    }
    pb_step_(ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK(pb_bg_rgb_(ui, sw, 0xBBu, 0x30u, 0x40u));

    /* Update BOTH s.bg and s.hbg before one update -> coalesced rebuild updates both normal & :hover! */
    v = pb_color_(0x12u, 0x34u, 0x56u, 0xFFu); LNV_REQUIRE(lnv_store_set(st, "s.bg", &v) == LNV_OK);
    v = pb_color_(0x78u, 0x9Au, 0xBCu, 0xFFu); LNV_REQUIRE(lnv_store_set(st, "s.hbg", &v) == LNV_OK);
    pb_step_(ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK(pb_bg_rgb_(ui, sw, 0x78u, 0x9Au, 0xBCu));
    {
        LnvEvent pev;
        memset(&pev, 0, sizeof(pev));
        pev.type = LNV_EVENT_POINTER_MOVE;
        pev.timestamp_ns = 64 * LNV_NS_PER_MS;
        pev.u.pointer.pointer_id = 1u;
        pev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
        pev.u.pointer.button = LNV_BUTTON_NONE;
        pev.u.pointer.x = 500.0f;
        pev.u.pointer.y = 400.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &pev));
    }
    pb_step_(ui, 64 * LNV_NS_PER_MS);
    LNV_CHECK(pb_bg_rgb_(ui, sw, 0x12u, 0x34u, 0x56u));

    /* OOM during style rebuild: old theme stays intact, on_eval_error fires, next update recovers! */
    ta.fail_after = 0;
    ta.failed = false;
    v = pb_color_(0xFEu, 0xDCu, 0xBAu, 0xFFu); LNV_REQUIRE(lnv_store_set(st, "s.bg", &v) == LNV_OK);
    pb_step_(ui, 80 * LNV_NS_PER_MS);
    ta.fail_after = -1;
    LNV_CHECK(pb_bg_rgb_(ui, sw, 0x12u, 0x34u, 0x56u));
    LNV_CHECK(elog.count >= 1u);
    pb_step_(ui, 96 * LNV_NS_PER_MS);
    LNV_CHECK(pb_bg_rgb_(ui, sw, 0xFEu, 0xDCu, 0xBAu));

    /* Update Repeat row 1 independently -> row 0 untouched, row 1 updated! */
    v = pb_color_(0x99u, 0x88u, 0x77u, 0xFFu); LNV_REQUIRE(lnv_store_set(st, "rows[1].bg", &v) == LNV_OK);
    pb_step_(ui, 112 * LNV_NS_PER_MS);
    LNV_CHECK(pb_bg_rgb_(ui, r0, 0x10u, 0x20u, 0x30u));
    LNV_CHECK(pb_bg_rgb_(ui, r1, 0x99u, 0x88u, 0x77u));

    /* Invalid value without fallback keeps old theme and fires on_eval_error ONCE with LNV_ERR_TYPE_MISMATCH. */
    {
        uint32_t prev_errs = elog.count;
        v = pb_str_("not-a-color"); LNV_REQUIRE(lnv_store_set(st, "s.bad", &v) == LNV_OK);
        pb_step_(ui, 128 * LNV_NS_PER_MS);
        LNV_CHECK(pb_bg_rgb_(ui, sw_bad, 0x22u, 0x66u, 0xAAu));
        LNV_CHECK_EQ_U64(elog.count, (uint64_t)prev_errs + 1u);
        LNV_CHECK_EQ_INT(elog.last_err, LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(strstr(elog.last_msg, "bg") != NULL);
    }

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    lnv_store_destroy(st);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(sctx), 0u);
    lnv_context_destroy(sctx);
}

/* ==== 14. Re-entrant destroy inside nested model->get, owner_node ASan safety, param depth === */

typedef struct PbKillModel_ {
    LnvModel           base;
    LnvLayoutInstance **inst_ptr;
    bool               arm_kill;
    bool               killed;
    char               val[32];
    PbRowSub_          subs[16];
    uint64_t           next_tok;
} PbKillModel_;

static LnvResult pb_km_get_(LnvModel *m, const char *path, LnvValue *out)
{
    PbKillModel_ *km = (PbKillModel_ *)m;
    memset(out, 0, sizeof(*out));
    if (strcmp(path, "k.v") == 0) {
        if (km->arm_kill && !km->killed && km->inst_ptr != NULL && *km->inst_ptr != NULL) {
            km->killed = true;
            lnv_layout_instance_destroy(*km->inst_ptr);
            *km->inst_ptr = NULL;
        }
        *out = pb_str_(km->val);
        return LNV_OK;
    }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult pb_km_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_tok)
{
    PbKillModel_ *km = (PbKillModel_ *)m;
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(km->subs); ++i) {
        if (!km->subs[i].active) {
            km->subs[i].active = true;
            snprintf(km->subs[i].path, sizeof(km->subs[i].path), "%s", path);
            km->subs[i].fn = fn;
            km->subs[i].user = user;
            km->subs[i].tok = ++km->next_tok;
            if (out_tok != NULL) *out_tok = km->subs[i].tok;
            return LNV_OK;
        }
    }
    return LNV_ERR_LIMIT_EXCEEDED;
}

static void pb_km_unsub_(LnvModel *m, uint64_t tok)
{
    PbKillModel_ *km = (PbKillModel_ *)m;
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(km->subs); ++i) {
        if (km->subs[i].active && km->subs[i].tok == tok) { km->subs[i].active = false; return; }
    }
}

static const LnvModelVtbl k_pb_km_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl),
    pb_km_get_,
    NULL,
    pb_km_sub_,
    pb_km_unsub_
};

static void test_pb_destroy_reentry_and_owner_node(void)
{
    /* Part A: model->get destroys instance at 3rd level of nested param evaluation during notify. */
    {
        static const char k_lib[] =
            "--! lnvl 1\n{ Library;\n"
            "  { Component; name = \"L1\"; params = { a = \"String\" }; { Text; id = \"t\"; text = bind \"'[' .. param.a .. ']'\"; }; };\n"
            "  { Component; name = \"L2\"; params = { b = \"String\" }; { L1; a = bind \"param.b .. '!'\"; }; };\n"
            "  { Component; name = \"L3\"; params = { c = \"String\" }; { L2; b = param \"c\"; }; };\n"
            "}\n";
        static const char k_ui[] =
            "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" }; { L3; id = \"l3\"; c = bind \"k.v\"; }; }\n";
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        PbKillModel_ km;
        size_t i;

        memset(&km, 0, sizeof(km));
        km.base.vtbl = &k_pb_km_vtbl_;
        km.inst_ptr = &inst;
        snprintf(km.val, sizeof(km.val), "ok");
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
        idesc.model = &km.base;
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
        pb_step_(ui, 16 * LNV_NS_PER_MS);
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, lnv_layout_instance_root(inst), "l3"), "[ok!]"));

        /* Trigger notify -> inner resolve_param calls model->get -> destroys inst while nested VM frames unwind! */
        km.arm_kill = true;
        snprintf(km.val, sizeof(km.val), "boom");
        for (i = 0u; i < LNV_ARRAY_COUNT(km.subs); ++i) {
            if (km.subs[i].active && strcmp(km.subs[i].path, "k.v") == 0 && km.subs[i].fn != NULL) {
                km.subs[i].fn(km.subs[i].user, "k.v");
            }
        }
        pb_step_(ui, 32 * LNV_NS_PER_MS);
        LNV_CHECK(km.killed);
        LNV_CHECK(inst == NULL);
        lnv_layout_doc_release(doc);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }

    /* Part B: owner_node safety across root replacement, comp_chain_depth 1->2->1, when toggle, and 0-param inner. */
    {
        static const char k_lib[] =
            "--! lnvl 1\n{ Library;\n"
            "  { Component; name = \"Leaf\"; params = { txt = \"String\" }; { Text; id = \"t\"; text = param \"txt\"; }; };\n"
            "  { Component; name = \"Wrap\"; params = { txt = \"String\" }; { Leaf; txt = param \"txt\"; }; };\n"
            "  { Component; name = \"ZeroInner\"; { Text; id = \"z\"; text = \"static_zero\"; }; };\n"
            "  { Component; name = \"OuterZero\"; params = { txt = \"String\" }; { ZeroInner; }; };\n"
            "  { Component; name = \"WhenRoot\"; params = { vis = \"Bool\", txt = \"String\" };\n"
            "    { Column; when = param \"vis\"; { Text; id = \"wt\"; text = param \"txt\"; }; };\n"
            "  };\n"
            "  { Component; name = \"WhenChild\"; params = { vis = \"Bool\", txt = \"String\" };\n"
            "    { Leaf; when = param \"vis\"; txt = param \"txt\"; };\n"
            "  };\n"
            "}\n";
        static const char k_ui_v1[] =
            "--! lnvl 1\n{ Leaf; id = \"r\"; uses = { \"res://lib.lnvl\" }; txt = bind \"m.t\"; }\n";
        static const char k_ui_v2[] =
            "--! lnvl 1\n{ Wrap; id = \"r\"; uses = { \"res://lib.lnvl\" }; txt = bind \"m.t\"; }\n";
        static const char k_ui_v3[] =
            "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" };\n"
            "  { WhenRoot; id = \"wr\"; vis = bind \"m.v\"; txt = bind \"m.t\"; };\n"
            "  { WhenChild; id = \"wc\"; vis = bind \"m.v\"; txt = bind \"m.t\"; };\n"
            "  { OuterZero; id = \"oz\"; txt = bind \"m.t\"; };\n"
            "}\n";
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvStore *st = NULL;
        LnvLayoutDoc *d1 = NULL, *d2 = NULL, *d3 = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        LnvValue v;

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
        v = pb_str_("A"); LNV_REQUIRE(lnv_store_set(st, "m.t", &v) == LNV_OK);
        v = pb_bool_(true); LNV_REQUIRE(lnv_store_set(st, "m.v", &v) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui_v1, &d1) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui_v2, &d2) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui_v3, &d3) == LNV_OK);
        idesc.model = lnv_store_model(st);

        /* Root comp_chain_depth 1 -> 2 -> 1 -> Column container, updating model after every switch! */
        LNV_REQUIRE(lnv_layout_instantiate(ui, d1, &idesc, &inst) == LNV_OK);
        pb_step_(ui, 16 * LNV_NS_PER_MS);
        LNV_CHECK(pb_text_eq_(ui, lnv_layout_instance_root(inst), "A"));

        LNV_CHECK_OK(lnv_layout_apply_patch(inst, d2, NULL));
        v = pb_str_("B"); LNV_REQUIRE(lnv_store_set(st, "m.t", &v) == LNV_OK);
        pb_step_(ui, 32 * LNV_NS_PER_MS);
        LNV_CHECK(pb_text_eq_(ui, lnv_layout_instance_root(inst), "B"));

        LNV_CHECK_OK(lnv_layout_apply_patch(inst, d1, NULL));
        v = pb_str_("C"); LNV_REQUIRE(lnv_store_set(st, "m.t", &v) == LNV_OK);
        pb_step_(ui, 48 * LNV_NS_PER_MS);
        LNV_CHECK(pb_text_eq_(ui, lnv_layout_instance_root(inst), "C"));

        LNV_CHECK_OK(lnv_layout_apply_patch(inst, d3, NULL));
        pb_step_(ui, 64 * LNV_NS_PER_MS);
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, lnv_layout_instance_root(inst), "wr/wt"), "C"));
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, lnv_layout_instance_root(inst), "wc"), "C"));
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, lnv_layout_instance_root(inst), "oz"), "static_zero"));

        /* Toggle when off -> mutate -> toggle back on: owner_node stays valid, no UAF! */
        v = pb_bool_(false); LNV_REQUIRE(lnv_store_set(st, "m.v", &v) == LNV_OK);
        pb_step_(ui, 80 * LNV_NS_PER_MS);
        LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, lnv_layout_instance_root(inst), "wr/wt")));
        LNV_CHECK(lnv_node_is_null(lnv_ui_find(ui, lnv_layout_instance_root(inst), "wc")));

        v = pb_str_("D"); LNV_REQUIRE(lnv_store_set(st, "m.t", &v) == LNV_OK);
        v = pb_bool_(true); LNV_REQUIRE(lnv_store_set(st, "m.v", &v) == LNV_OK);
        pb_step_(ui, 96 * LNV_NS_PER_MS);
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, lnv_layout_instance_root(inst), "wr/wt"), "D"));
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, lnv_layout_instance_root(inst), "wc"), "D"));

        v = pb_str_("E"); LNV_REQUIRE(lnv_store_set(st, "m.t", &v) == LNV_OK);
        pb_step_(ui, 112 * LNV_NS_PER_MS);
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, lnv_layout_instance_root(inst), "wr/wt"), "E"));
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, lnv_layout_instance_root(inst), "wc"), "E"));

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(d3);
        lnv_layout_doc_release(d2);
        lnv_layout_doc_release(d1);
        lnv_store_destroy(st);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }

    /* Part C: forged cyclic COMPONENT_REF in .lnvlb cannot loop or overflow stack. */
    {
        static const char k_cyc_lib[] =
            "--! lnvl 1\n{ Library;\n"
            "  { Component; name = \"A\"; params = { x = \"String\" }; { Text; text = param \"x\"; }; };\n"
            "}\n";
        static const char k_cyc_src[] =
            "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" };\n"
            "  { A; x = bind \"m.x\"; };\n"
            "}\n";
        const LnvAllocator *al = lnv_default_allocator();
        PbMemFile_ file = { "lib.lnvl", k_cyc_lib, strlen(k_cyc_lib) };
        LnvlSemaResResolver rr;
        LnvlCst *cst = NULL;
        LnvlSemaDoc *sdoc = NULL;
        LnvlSemaDiagList *diags = NULL;
        LnvlSemaOptions sopts;
        uint8_t *bin = NULL;
        size_t bin_len = 0u;
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvLayoutDoc *bdoc = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvResult r;

        memset(&rr, 0, sizeof(rr));
        rr.user = &file;
        rr.exists = pb_res_exists_;
        rr.read_all = pb_res_read_all_;
        memset(&sopts, 0, sizeof(sopts));
        sopts.res_resolver = &rr;
        LNV_REQUIRE(lnvl_parse(al, k_cyc_src, strlen(k_cyc_src), LNVL_PARSE_DEFAULT, &cst) == LNV_OK);
        LNV_REQUIRE(lnvl_sema_analyze(al, cst, &sopts, &sdoc, &diags) == LNV_OK);
        lnvl_sema_diag_list_destroy(diags);
        lnvl_cst_destroy(cst);
        /* Forge A's template root to call A itself, forwarding x = param "x". */
        LNV_REQUIRE(sdoc->comp_count == 1u && sdoc->comps[0].template_root_node < sdoc->node_count);
        {
            LnvlSemaNode *troot = &sdoc->nodes[sdoc->comps[0].template_root_node];
            troot->kind = LNVL_SNODE_COMPONENT_REF;
            troot->sym_widget = 0u;
            if (troot->prop_count > 0u) {
                sdoc->prop_assigns[troot->prop_start].sym_prop = sdoc->comps[0].param_start;
            }
        }
        LNV_REQUIRE(lnvl_binary_encode(sdoc, false, al, &bin, &bin_len) == LNV_OK);
        lnvl_sema_doc_destroy(sdoc);

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        r = lnv_layout_load_binary(ctx, bin, bin_len, NULL, &bdoc, NULL);
        lnv_free(al, bin, bin_len, 1u);
        if (r == LNV_OK) {
            LnvResult ir = lnv_layout_instantiate(ui, bdoc, NULL, &inst);
            LNV_CHECK(ir != LNV_OK);
            LNV_CHECK(inst == NULL);
            lnv_layout_doc_release(bdoc);
        }
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

/* ==== 15. KI-1325: Keyed Repeat reorder reuse (250-round fuzz, focus/draft, all 7 kinds, OOM) */

typedef struct Ki1325Row_ {
    char     id[16];
    char     name[32];
    char     note[32];
    char     draft[32];
    char     slot_txt[32];
    char     opt_txt[32];
    char     bg[16];
    char     hbg[16];
    bool     show;
    bool     show_opt;
    int32_t  sub_count;
    struct {
        char sid[16];
        char val[24];
    } subs[3];
} Ki1325Row_;

typedef struct Ki1325Model_ {
    LnvModel    base;
    Ki1325Row_  rows[8];
    int32_t     count;
    PbRowSub_   subs[256];
    uint64_t    next_tok;
    const char *fail_sub_once_path;
    uint32_t    fail_sub_hits;
} Ki1325Model_;

static LnvResult ki1325_get_(LnvModel *m, const char *path, LnvValue *out)
{
    Ki1325Model_ *km = (Ki1325Model_ *)m;
    int idx = -1, sidx = -1;
    char field[32], sfield[32];
    memset(out, 0, sizeof(*out));
    if (strcmp(path, "rows.count") == 0) { *out = pb_i32_(km->count); return LNV_OK; }
    if (sscanf(path, "rows[%d].subs[%d].%31s", &idx, &sidx, sfield) == 3 &&
        idx >= 0 && idx < km->count && sidx >= 0 && sidx < km->rows[idx].sub_count) {
        if (strcmp(sfield, "sid") == 0) { *out = pb_str_(km->rows[idx].subs[sidx].sid); return LNV_OK; }
        if (strcmp(sfield, "val") == 0) { *out = pb_str_(km->rows[idx].subs[sidx].val); return LNV_OK; }
    }
    if (sscanf(path, "rows[%d].subs.%31s", &idx, sfield) == 2 && idx >= 0 && idx < km->count) {
        if (strcmp(sfield, "count") == 0) { *out = pb_i32_(km->rows[idx].sub_count); return LNV_OK; }
    }
    if (sscanf(path, "rows[%d].%31s", &idx, field) == 2 && idx >= 0 && idx < km->count) {
        if (strcmp(field, "id") == 0) { *out = pb_str_(km->rows[idx].id); return LNV_OK; }
        if (strcmp(field, "name") == 0) { *out = pb_str_(km->rows[idx].name); return LNV_OK; }
        if (strcmp(field, "note") == 0) { *out = pb_str_(km->rows[idx].note); return LNV_OK; }
        if (strcmp(field, "draft") == 0) { *out = pb_str_(km->rows[idx].draft); return LNV_OK; }
        if (strcmp(field, "slot_txt") == 0) { *out = pb_str_(km->rows[idx].slot_txt); return LNV_OK; }
        if (strcmp(field, "opt_txt") == 0) { *out = pb_str_(km->rows[idx].opt_txt); return LNV_OK; }
        if (strcmp(field, "bg") == 0) { *out = pb_str_(km->rows[idx].bg); return LNV_OK; }
        if (strcmp(field, "hbg") == 0) { *out = pb_str_(km->rows[idx].hbg); return LNV_OK; }
        if (strcmp(field, "show") == 0) { *out = pb_bool_(km->rows[idx].show); return LNV_OK; }
        if (strcmp(field, "show_opt") == 0) { *out = pb_bool_(km->rows[idx].show_opt); return LNV_OK; }
    }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult ki1325_set_(LnvModel *m, const char *path, const LnvValue *val)
{
    Ki1325Model_ *km = (Ki1325Model_ *)m;
    int idx = -1;
    char field[32];
    if (val == NULL || val->type != LNV_VALUE_STRING) return LNV_ERR_INVALID_ARGUMENT;
    if (sscanf(path, "rows[%d].%31s", &idx, field) == 2 && idx >= 0 && idx < km->count) {
        size_t len = val->u.str.len;
        const char *ptr = val->u.str.ptr != NULL ? val->u.str.ptr : "";
        if (strcmp(field, "note") == 0) {
            if (len >= sizeof(km->rows[idx].note)) len = sizeof(km->rows[idx].note) - 1u;
            memcpy(km->rows[idx].note, ptr, len);
            km->rows[idx].note[len] = '\0';
            return LNV_OK;
        }
        if (strcmp(field, "draft") == 0) {
            if (len >= sizeof(km->rows[idx].draft)) len = sizeof(km->rows[idx].draft) - 1u;
            memcpy(km->rows[idx].draft, ptr, len);
            km->rows[idx].draft[len] = '\0';
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult ki1325_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_tok)
{
    Ki1325Model_ *km = (Ki1325Model_ *)m;
    size_t i;
    if (km->fail_sub_once_path != NULL && strcmp(km->fail_sub_once_path, path) == 0) {
        km->fail_sub_once_path = NULL;
        km->fail_sub_hits++;
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(km->subs); ++i) {
        if (!km->subs[i].active) {
            km->subs[i].active = true;
            snprintf(km->subs[i].path, sizeof(km->subs[i].path), "%s", path);
            km->subs[i].fn = fn;
            km->subs[i].user = user;
            km->subs[i].tok = ++km->next_tok;
            if (out_tok != NULL) *out_tok = km->subs[i].tok;
            return LNV_OK;
        }
    }
    return LNV_ERR_LIMIT_EXCEEDED;
}

static void ki1325_unsub_(LnvModel *m, uint64_t tok)
{
    Ki1325Model_ *km = (Ki1325Model_ *)m;
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(km->subs); ++i) {
        if (km->subs[i].active && km->subs[i].tok == tok) { km->subs[i].active = false; return; }
    }
}

static void ki1325_notify_(Ki1325Model_ *km, const char *path)
{
    PbRowSub_ snap[256];
    size_t i;
    memcpy(snap, km->subs, sizeof(snap));
    for (i = 0u; i < LNV_ARRAY_COUNT(snap); ++i) {
        if (snap[i].active && strcmp(snap[i].path, path) == 0 && snap[i].fn != NULL) {
            snap[i].fn(snap[i].user, path);
        }
    }
}

static const LnvModelVtbl k_ki1325_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl),
    ki1325_get_,
    ki1325_set_,
    ki1325_sub_,
    ki1325_unsub_
};

static uint32_t ki1325_rng_(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    *state = x;
    return x;
}

static void ki1325_init_row_(Ki1325Row_ *r, uint32_t id_num, uint32_t seed)
{
    static const char *const k_cols[6] = { "#112233", "#224466", "#336699", "#663322", "#446622", "#552266" };
    static const char *const k_hcols[6] = { "#aa1122", "#22aa44", "#2244aa", "#aa6611", "#66aa22", "#aa22aa" };
    memset(r, 0, sizeof(*r));
    snprintf(r->id, sizeof(r->id), "k%u", (unsigned)id_num);
    snprintf(r->name, sizeof(r->name), "N%u_%u", (unsigned)id_num, (unsigned)(seed % 97u));
    snprintf(r->note, sizeof(r->note), "nt%u", (unsigned)id_num);
    snprintf(r->draft, sizeof(r->draft), "dr%u", (unsigned)id_num);
    snprintf(r->slot_txt, sizeof(r->slot_txt), "sl%u", (unsigned)id_num);
    snprintf(r->opt_txt, sizeof(r->opt_txt), "op%u", (unsigned)id_num);
    snprintf(r->bg, sizeof(r->bg), "%s", k_cols[seed % 6u]);
    snprintf(r->hbg, sizeof(r->hbg), "%s", k_hcols[(seed / 6u) % 6u]);
    r->show = ((seed & 1u) != 0u);
    r->show_opt = ((seed & 2u) != 0u);
    r->sub_count = 1 + (int32_t)(seed % 2u);
    snprintf(r->subs[0].sid, sizeof(r->subs[0].sid), "s0");
    snprintf(r->subs[0].val, sizeof(r->subs[0].val), "v%u_0", (unsigned)id_num);
    snprintf(r->subs[1].sid, sizeof(r->subs[1].sid), "s1");
    snprintf(r->subs[1].val, sizeof(r->subs[1].val), "v%u_1", (unsigned)id_num);
}

static bool ki1325_trees_eq_(LnvUi *ui_a, LnvNode a, LnvUi *ui_b, LnvNode b)
{
    LnvNode ca, cb;
    LnvValue va, vb;
    if (lnv_node_is_null(a) != lnv_node_is_null(b)) return false;
    if (lnv_node_is_null(a)) return true;
    if (lnv_node_widget(ui_a, a) != lnv_node_widget(ui_b, b)) return false;
    if (lnv_node_child_count(ui_a, a) != lnv_node_child_count(ui_b, b)) return false;

    if ((lnv_node_widget(ui_a, a) == LNV_WIDGET_TEXT || lnv_node_widget(ui_a, a) == LNV_WIDGET_TEXT_FIELD) &&
        lnv_node_get(ui_a, a, LNV_PROP_TEXT, &va) == LNV_OK &&
        lnv_node_get(ui_b, b, LNV_PROP_TEXT, &vb) == LNV_OK) {
        if (va.type != vb.type) return false;
        if (va.type == LNV_VALUE_STRING) {
            if (va.u.str.len != vb.u.str.len) return false;
            if (va.u.str.len > 0u && memcmp(va.u.str.ptr, vb.u.str.ptr, va.u.str.len) != 0) return false;
        }
    }
    if (lnv_node_get(ui_a, a, LNV_PROP_BACKGROUND, &va) == LNV_OK &&
        lnv_node_get(ui_b, b, LNV_PROP_BACKGROUND, &vb) == LNV_OK) {
        if (va.type != vb.type) return false;
        if (va.type == LNV_VALUE_BRUSH) {
            if (va.u.brush.color.r != vb.u.brush.color.r ||
                va.u.brush.color.g != vb.u.brush.color.g ||
                va.u.brush.color.b != vb.u.brush.color.b ||
                va.u.brush.color.a != vb.u.brush.color.a) return false;
        }
    }

    ca = lnv_node_first_child(ui_a, a);
    cb = lnv_node_first_child(ui_b, b);
    while (!lnv_node_is_null(ca) && !lnv_node_is_null(cb)) {
        if (!ki1325_trees_eq_(ui_a, ca, ui_b, cb)) return false;
        ca = lnv_node_next_sibling(ui_a, ca);
        cb = lnv_node_next_sibling(ui_b, cb);
    }
    return lnv_node_is_null(ca) && lnv_node_is_null(cb);
}

static void test_ki1325_repeat_keyed_reorder(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n{ Library;\n"
        "  { Component; name = \"RowComp\";\n"
        "    params = { name = \"String\", idx = \"Int32\", draft = \"String\", bg = \"Color\", hbg = \"Color\", show_opt = \"Bool\" };\n"
        "    { Column;\n"
        "      { Panel; id = \"sw\"; width = 20; height = 10;\n"
        "        style = style { background = param \"bg\"; [\":hover\"] = { background = param \"hbg\"; }; };\n"
        "      };\n"
        "      { Text; id = \"hdr\"; text = bind \"fmt('{0}:{1}', param.idx, param.name)\"; };\n"
        "      { Text; id = \"tr_lbl\"; text = tr(\"row.tr\", param \"name\"); };\n"
        "      { TextField; id = \"tf_par\"; text = param \"draft\"; };\n"
        "      { Slot; };\n"
        "      { Column; id = \"opt_box\"; when = param \"show_opt\"; { Slot; name = \"opt\"; }; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n{ Column; id = \"root\"; uses = { \"res://lib.lnvl\" };\n"
        "  { Repeat; items = bind \"rows\"; key = \"id\";\n"
        "    { RowComp;\n"
        "      name = bind \"item.name\";\n"
        "      idx = bind \"index\";\n"
        "      draft = bind { \"item.draft\", mode = \"twoway\" };\n"
        "      bg = bind \"item.bg\";\n"
        "      hbg = bind \"item.hbg\";\n"
        "      show_opt = bind \"item.show_opt\";\n"
        "      { Text; id = \"vis\"; when = bind \"item.show\"; text = bind \"'V:' .. item.name\"; };\n"
        "      { TextField; id = \"tf_dir\"; text = bind { \"item.note\", mode = \"twoway\" }; };\n"
        "      { Text; id = \"sl_txt\"; text = bind \"item.slot_txt .. '@' .. index\"; };\n"
        "      { Repeat; items = bind \"item.subs\"; key = \"sid\";\n"
        "        { Text; text = bind \"item.val .. '/' .. index\"; };\n"
        "      };\n"
        "      { Text; slot = \"opt\"; id = \"opt_txt\"; text = bind \"item.opt_txt .. '#' .. index\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";

    /* Part A: Focus + half-typed draft text + node identity + twoway write-back to new index! */
    {
        static const char k_focus_ui[] =
            "--! lnvl 1\n{ Column; id = \"root\"; uses = { \"res://lib.lnvl\" };\n"
            "  { Repeat; items = bind \"rows\"; key = \"id\";\n"
            "    { RowComp; name = bind \"item.name\"; idx = bind \"index\";\n"
            "      draft = bind { \"item.draft\", mode = \"twoway\" }; bg = bind \"item.bg\"; hbg = bind \"item.hbg\"; show_opt = false;\n"
            "      { TextField; id = \"local_tf\"; };\n"
            "      { TextField; id = \"dir_tf\"; text = bind { \"item.note\", mode = \"twoway\" }; };\n"
            "    };\n"
            "  };\n"
            "}\n";
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        Ki1325Model_ km;
        const char *lang = "en";
        LnvNode root, r0, r1, saved_r0, local_tf, par_tf, dir_tf;
        LnvValue v;

        memset(&km, 0, sizeof(km));
        km.base.vtbl = &k_ki1325_vtbl_;
        km.count = 2;
        ki1325_init_row_(&km.rows[0], 1u, 11u);
        ki1325_init_row_(&km.rows[1], 2u, 22u);

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_focus_ui, &doc) == LNV_OK);
        hooks.resolve_tr = pb_tr_cb_;
        hooks.user = &lang;
        idesc.model = &km.base;
        idesc.hooks = &hooks;
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
        pb_step_(ui, 16 * LNV_NS_PER_MS);
        root = lnv_layout_instance_root(inst);

        r0 = lnv_node_first_child(ui, root);
        saved_r0 = r0;
        par_tf = lnv_ui_find(ui, r0, "tf_par");
        local_tf = lnv_ui_find(ui, r0, "local_tf");
        dir_tf = lnv_ui_find(ui, r0, "dir_tf");
        LNV_REQUIRE(!lnv_node_is_null(local_tf) && !lnv_node_is_null(par_tf) && !lnv_node_is_null(dir_tf));

        /* Focus local_tf and enter half-typed draft text not stored in model. */
        LNV_CHECK_OK(lnv_node_focus(ui, local_tf, LNV_FOCUS_PROGRAM));
        v = pb_str_("half typed...");
        LNV_CHECK_OK(lnv_node_set(ui, local_tf, LNV_PROP_TEXT, &v));
        pb_step_(ui, 32 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, local_tf.id);

        /* Prepend a new row k3 at index 0 -> k1 moves from index 0 to index 1! */
        km.rows[2] = km.rows[1];
        km.rows[1] = km.rows[0];
        ki1325_init_row_(&km.rows[0], 3u, 33u);
        km.count = 3;
        ki1325_notify_(&km, "rows");
        pb_step_(ui, 48 * LNV_NS_PER_MS);

        r1 = lnv_node_next_sibling(ui, lnv_node_first_child(ui, root));
        LNV_CHECK_EQ_U64(r1.id, saved_r0.id);
        LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, local_tf.id);
        LNV_CHECK(pb_text_eq_(ui, local_tf, "half typed..."));
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, r1, "hdr"), "1:N1_11"));

        /* Edit BOTH param-direct TWOWAY and direct TWOWAY on moved row -> writes to rows[1], NOT rows[0]! */
        v = pb_str_("edited_par"); LNV_CHECK_OK(lnv_node_set(ui, par_tf, LNV_PROP_TEXT, &v));
        v = pb_str_("edited_dir"); LNV_CHECK_OK(lnv_node_set(ui, dir_tf, LNV_PROP_TEXT, &v));
        pb_step_(ui, 64 * LNV_NS_PER_MS);
        LNV_CHECK(strcmp(km.rows[1].draft, "edited_par") == 0);
        LNV_CHECK(strcmp(km.rows[1].note, "edited_dir") == 0);
        LNV_CHECK(strcmp(km.rows[0].draft, "dr3") == 0);
        LNV_CHECK(strcmp(km.rows[0].note, "nt3") == 0);

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }

    /* Part B: 250 randomized insert/delete/reorder/edit rounds comparing every node & property against fresh build! */
    {
        LnvContext *ctx = NULL;
        LnvUi *ui_live = NULL, *ui_fresh = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        Ki1325Model_ km;
        const char *lang = "en";
        uint32_t rng = 0x1325cafeu;
        uint32_t next_id = 10u;
        int round;

        memset(&km, 0, sizeof(km));
        km.base.vtbl = &k_ki1325_vtbl_;
        km.count = 4;
        for (round = 0; round < 4; ++round) {
            ki1325_init_row_(&km.rows[round], (uint32_t)(round + 1), ki1325_rng_(&rng));
        }

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui_live) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui_fresh) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui_live, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui_fresh, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
        hooks.resolve_tr = pb_tr_cb_;
        hooks.user = &lang;
        idesc.model = &km.base;
        idesc.hooks = &hooks;
        LNV_REQUIRE(lnv_layout_instantiate(ui_live, doc, &idesc, &inst) == LNV_OK);
        pb_step_(ui_live, 16 * LNV_NS_PER_MS);

        for (round = 0; round < 250; ++round) {
            char prev_ids[8][16];
            uint64_t prev_nodes[8];
            int32_t prev_cnt = km.count;
            int32_t i;
            LnvNode n = lnv_node_first_child(ui_live, lnv_layout_instance_root(inst));
            uint32_t op = ki1325_rng_(&rng) % 6u;
            memset(prev_ids, 0, sizeof(prev_ids));
            memset(prev_nodes, 0, sizeof(prev_nodes));
            for (i = 0; i < prev_cnt && i < 8; ++i) {
                snprintf(prev_ids[i], sizeof(prev_ids[i]), "%s", km.rows[i].id);
                prev_nodes[i] = n.id;
                n = lnv_node_next_sibling(ui_live, n);
            }

            if (op == 0u && km.count < 7) {
                /* Insert at random position (often 0). */
                int32_t pos = (ki1325_rng_(&rng) & 1u) ? 0 : (int32_t)(ki1325_rng_(&rng) % (uint32_t)(km.count + 1));
                for (i = km.count; i > pos; --i) km.rows[i] = km.rows[i - 1];
                ki1325_init_row_(&km.rows[pos], next_id++, ki1325_rng_(&rng));
                km.count++;
                ki1325_notify_(&km, "rows");
            } else if (op == 1u && km.count > 1) {
                /* Delete at random position. */
                int32_t pos = (int32_t)(ki1325_rng_(&rng) % (uint32_t)km.count);
                for (i = pos; i + 1 < km.count; ++i) km.rows[i] = km.rows[i + 1];
                km.count--;
                ki1325_notify_(&km, "rows");
            } else if (op == 2u && km.count >= 2) {
                /* Swap two distinct rows. */
                int32_t a = (int32_t)(ki1325_rng_(&rng) % (uint32_t)km.count);
                int32_t b = (int32_t)(ki1325_rng_(&rng) % (uint32_t)km.count);
                Ki1325Row_ tmp = km.rows[a];
                km.rows[a] = km.rows[b];
                km.rows[b] = tmp;
                ki1325_notify_(&km, "rows");
            } else if (op == 3u && km.count >= 2) {
                /* Reverse entire array. */
                for (i = 0; i < km.count / 2; ++i) {
                    Ki1325Row_ tmp = km.rows[i];
                    km.rows[i] = km.rows[km.count - 1 - i];
                    km.rows[km.count - 1 - i] = tmp;
                }
                ki1325_notify_(&km, "rows");
            } else if (op == 4u && km.count >= 1) {
                /* Targeted field mutation on ONE moved row (without notifying "rows")! */
                int32_t pos = (int32_t)(ki1325_rng_(&rng) % (uint32_t)km.count);
                uint32_t which = ki1325_rng_(&rng) % 6u;
                char pbuf[64];
                if (which == 0u) {
                    snprintf(km.rows[pos].name, sizeof(km.rows[pos].name), "E%d_%u", round, (unsigned)(ki1325_rng_(&rng) % 99u));
                    snprintf(pbuf, sizeof(pbuf), "rows[%d].name", pos);
                } else if (which == 1u) {
                    km.rows[pos].show = !km.rows[pos].show;
                    snprintf(pbuf, sizeof(pbuf), "rows[%d].show", pos);
                } else if (which == 2u) {
                    km.rows[pos].show_opt = !km.rows[pos].show_opt;
                    snprintf(pbuf, sizeof(pbuf), "rows[%d].show_opt", pos);
                } else if (which == 3u) {
                    snprintf(km.rows[pos].bg, sizeof(km.rows[pos].bg), "#%02x%02x%02x",
                             (unsigned)(32u + (round * 13u) % 180u), (unsigned)(40u + (pos * 29u) % 180u), 0x88u);
                    snprintf(pbuf, sizeof(pbuf), "rows[%d].bg", pos);
                } else if (which == 4u) {
                    snprintf(km.rows[pos].slot_txt, sizeof(km.rows[pos].slot_txt), "S%d", round);
                    snprintf(pbuf, sizeof(pbuf), "rows[%d].slot_txt", pos);
                } else {
                    snprintf(km.rows[pos].subs[0].val, sizeof(km.rows[pos].subs[0].val), "sub%d", round);
                    snprintf(pbuf, sizeof(pbuf), "rows[%d].subs[0].val", pos);
                }
                ki1325_notify_(&km, pbuf);
            } else if (km.count >= 2) {
                /* Rotate left by 1 + toggle show_opt on moved row 0. */
                Ki1325Row_ first = km.rows[0];
                for (i = 0; i + 1 < km.count; ++i) km.rows[i] = km.rows[i + 1];
                km.rows[km.count - 1] = first;
                km.rows[0].show_opt = !km.rows[0].show_opt;
                ki1325_notify_(&km, "rows");
            }

            pb_step_(ui_live, (int64_t)(round + 2) * 16 * LNV_NS_PER_MS);

            /* Verify surviving keys kept exact same root LnvNode handle! */
            n = lnv_node_first_child(ui_live, lnv_layout_instance_root(inst));
            for (i = 0; i < km.count && i < 8; ++i) {
                int32_t j;
                for (j = 0; j < prev_cnt && j < 8; ++j) {
                    if (strcmp(km.rows[i].id, prev_ids[j]) == 0) {
                        LNV_CHECK_EQ_U64(n.id, prev_nodes[j]);
                        break;
                    }
                }
                n = lnv_node_next_sibling(ui_live, n);
            }

            /* Compare ENTIRE live UI tree against a fresh instance! */
            {
                LnvLayoutInstance *fresh = NULL;
                LNV_REQUIRE(lnv_layout_instantiate(ui_fresh, doc, &idesc, &fresh) == LNV_OK);
                pb_step_(ui_fresh, (int64_t)(round + 2) * 16 * LNV_NS_PER_MS);
                LNV_CHECK(ki1325_trees_eq_(ui_live, lnv_layout_instance_root(inst),
                                           ui_fresh, lnv_layout_instance_root(fresh)));
                lnv_layout_instance_destroy(fresh);
            }
        }

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc);
        lnv_ui_destroy(ui_fresh);
        lnv_ui_destroy(ui_live);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }

    /* Part C: OOM during keyed reorder falls back to rebuild or rolls back cleanly like b4_l! */
    {
        PbAllocCtx_ ta;
        LnvAllocator al;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        Ki1325Model_ km;
        const char *lang = "en";
        int64_t at;
        LnvNode root;

        pb_alloc_init_(&ta, &al);
        cd.allocator = &al;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);

        memset(&km, 0, sizeof(km));
        km.base.vtbl = &k_ki1325_vtbl_;
        km.count = 3;
        ki1325_init_row_(&km.rows[0], 1u, 1u);
        ki1325_init_row_(&km.rows[1], 2u, 2u);
        ki1325_init_row_(&km.rows[2], 3u, 3u);
        hooks.resolve_tr = pb_tr_cb_;
        hooks.user = &lang;
        idesc.model = &km.base;
        idesc.hooks = &hooks;
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
        pb_step_(ui, 16 * LNV_NS_PER_MS);
        root = lnv_layout_instance_root(inst);

        /* C1: Persistent OOM during reorder -> full-list rollback keeps old tree valid; retry succeeds after OOM! */
        {
            uint32_t saw_outer_rollback = 0u;
            for (at = 0; at < 400; ++at) {
                LnvNode old0 = lnv_node_first_child(ui, root);
                LnvNode old1 = lnv_node_next_sibling(ui, old0);
                LnvNode old2 = lnv_node_next_sibling(ui, old1);
                Ki1325Row_ tmp = km.rows[0];
                km.rows[0] = km.rows[2];
                km.rows[2] = km.rows[1];
                km.rows[1] = tmp;

                ta.fail_once = false;
                ta.fail_after = at;
                ta.failed = false;
                ki1325_notify_(&km, "rows");
                ta.fail_after = -1;
                if (ta.failed) {
                    uint64_t cur0 = lnv_node_first_child(ui, root).id;
                    /* Either outer Repeat rolled back cleanly (cur0 == old0), or outer committed & inner sync deferred (cur0 == old2). */
                    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 3u);
                    LNV_CHECK(cur0 == old0.id || cur0 == old2.id);
                    if (cur0 == old0.id) saw_outer_rollback++;
                }
                /* After lifting OOM, deferred retry must converge cleanly to exact new order! */
                pb_step_(ui, (int64_t)(at * 2 + 2) * 16 * LNV_NS_PER_MS);
                pb_step_(ui, (int64_t)(at * 2 + 3) * 16 * LNV_NS_PER_MS);
                LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 3u);
                {
                    LnvNode r0 = lnv_node_first_child(ui, root);
                    char expect[64];
                    snprintf(expect, sizeof(expect), "0:%s", km.rows[0].name);
                    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, r0, "hdr"), expect));
                }
                if (!ta.failed) break;
            }
            LNV_CHECK(at > 5 && at < 400);
            /* Single-prefix-per-row allocation has ~5 pre-commit OOM points (old_order, plan, 3 row prefixes). */
            LNV_CHECK(saw_outer_rollback >= 4u);
        }

        /* C2: Single-alloc transient OOM during keyed reorder rolls back cleanly and retries on next update,
         * preserving every surviving row's LnvNode identity (RFC-0044 §3). */
        {
            for (at = 0; at < 400; ++at) {
                LnvNode old0 = lnv_node_first_child(ui, root);
                LnvNode old1 = lnv_node_next_sibling(ui, old0);
                LnvNode old2 = lnv_node_next_sibling(ui, old1);
                uint64_t old_ids[3] = { old0.id, old1.id, old2.id };
                Ki1325Row_ tmp = km.rows[0];
                km.rows[0] = km.rows[1];
                km.rows[1] = km.rows[2];
                km.rows[2] = tmp;

                ta.fail_once = true;
                ta.fail_after = at;
                ta.failed = false;
                ki1325_notify_(&km, "rows");
                ta.fail_after = -1;
                ta.fail_once = false;
                pb_step_(ui, (int64_t)(500 + at * 2) * 16 * LNV_NS_PER_MS);
                pb_step_(ui, (int64_t)(501 + at * 2) * 16 * LNV_NS_PER_MS);
                LNV_CHECK_EQ_U64(lnv_node_child_count(ui, root), 3u);
                {
                    LnvNode r0 = lnv_node_first_child(ui, root);
                    LnvNode r1 = lnv_node_next_sibling(ui, r0);
                    LnvNode r2 = lnv_node_next_sibling(ui, r1);
                    char expect[64];
                    LNV_CHECK_EQ_U64(r0.id, old_ids[1]);
                    LNV_CHECK_EQ_U64(r1.id, old_ids[2]);
                    LNV_CHECK_EQ_U64(r2.id, old_ids[0]);
                    snprintf(expect, sizeof(expect), "0:%s", km.rows[0].name);
                    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, r0, "hdr"), expect));
                }
                if (!ta.failed) break;
            }
            LNV_CHECK(at > 5 && at < 400);
        }

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }

    /* Part D: Unkeyed Repeat (idx:) behavior stays unchanged (reuses by index, never swaps nodes). */
    {
        static const char k_unkeyed[] =
            "--! lnvl 1\n{ Column; { Repeat; items = bind \"rows\"; { Text; text = bind \"item.name\"; }; }; }\n";
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        Ki1325Model_ km;
        LnvNode root, r0_before, r1_before;

        memset(&km, 0, sizeof(km));
        km.base.vtbl = &k_ki1325_vtbl_;
        km.count = 2;
        ki1325_init_row_(&km.rows[0], 1u, 1u);
        ki1325_init_row_(&km.rows[1], 2u, 2u);
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_layout_load_text(ctx, k_unkeyed, strlen(k_unkeyed), NULL, &doc, NULL) == LNV_OK);
        idesc.model = &km.base;
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
        pb_step_(ui, 16 * LNV_NS_PER_MS);
        root = lnv_layout_instance_root(inst);
        r0_before = lnv_node_first_child(ui, root);
        r1_before = lnv_node_next_sibling(ui, r0_before);

        {
            Ki1325Row_ tmp = km.rows[0];
            km.rows[0] = km.rows[1];
            km.rows[1] = tmp;
        }
        ki1325_notify_(&km, "rows");
        pb_step_(ui, 32 * LNV_NS_PER_MS);
        /* Unkeyed rows match by idx:0 / idx:1, so index 0 keeps r0_before and index 1 keeps r1_before. */
        LNV_CHECK_EQ_U64(lnv_node_first_child(ui, root).id, r0_before.id);
        LNV_CHECK_EQ_U64(lnv_node_next_sibling(ui, lnv_node_first_child(ui, root)).id, r1_before.id);

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

static void test_pb_tr_param_in_concat(void)
{
    /* RFC-0044 §7 #17: param backed by tr(...) with dynamic args used in the middle of string concat
     * (including a dynamically constructed prefix in the VM scratch buffer) must not clobber prefix/suffix. */
    static const char k_lib[] =
        "--! lnvl 1\n"
        "{ Library;\n"
        "  { Component; name = \"Wrap\"; params = { t = \"String\" };\n"
        "    { Column;\n"
        "      { Text; id = \"lit\"; text = bind \"'A' .. param.t .. 'B'\"; };\n"
        "      { Text; id = \"dyn\"; text = bind \"('L-' .. 'PRE:') .. param.t .. (':POST-' .. 'R')\"; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n"
        "{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { Wrap; id = \"w\"; t = tr(\"k\", bind \"x\"); };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *store = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    const char *lang = "en";
    LnvValue v;
    LnvNode root;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &store) == LNV_OK);
    v = pb_str_("hi"); LNV_REQUIRE(lnv_store_set(store, "x", &v) == LNV_OK);
    LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
    hooks.resolve_tr = pb_tr_cb_;
    hooks.user = &lang;
    idesc.model = lnv_store_model(store);
    idesc.hooks = &hooks;
    LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
    pb_step_(ui, 16 * LNV_NS_PER_MS);

    root = lnv_layout_instance_root(inst);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "w/lit"), "Aen:k(hi)B"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "w/dyn"), "L-PRE:en:k(hi):POST-R"));

    v = pb_str_("world"); LNV_REQUIRE(lnv_store_set(store, "x", &v) == LNV_OK);
    pb_step_(ui, 32 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "w/lit"), "Aen:k(world)B"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "w/dyn"), "L-PRE:en:k(world):POST-R"));

    lang = "zh";
    LNV_CHECK_OK(lnv_layout_instance_retranslate(inst));
    pb_step_(ui, 48 * LNV_NS_PER_MS);
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "w/lit"), "Azh:k(world)B"));
    LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "w/dyn"), "L-PRE:zh:k(world):POST-R"));

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    lnv_store_destroy(store);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_pb_keyed_row_subscribe_retry(void)
{
    /* RFC-0044 §7 #15: when model->subscribe fails once during a keyed Repeat row move,
     * the row is queued for retry on the next update and keeps tracking data changes afterward. */
    static const char k_lib[] =
        "--! lnvl 1\n{ Library;\n"
        "  { Component; name = \"SubRow\"; params = { name = \"String\", idx = \"Int32\" };\n"
        "    { Column;\n"
        "      { Text; id = \"hdr\"; text = bind \"fmt('{0}:{1}', param.idx, param.name)\"; };\n"
        "      { Slot; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    static const char k_ui[] =
        "--! lnvl 1\n{ Column; id = \"root\"; uses = { \"res://lib.lnvl\" };\n"
        "  { Repeat; items = bind \"rows\"; key = \"id\";\n"
        "    { SubRow; name = bind \"item.name\"; idx = bind \"index\";\n"
        "      { TextField; id = \"note\"; text = bind { \"item.note\", mode = \"twoway\" }; };\n"
        "    };\n"
        "  };\n"
        "}\n";
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    Ki1325Model_ km;
    LnvNode root, r0_saved, r1, hdr, note;
    PbErrLog_ elog;
    int phase, step;

    for (phase = 0; phase < 2; ++phase) {
        memset(&km, 0, sizeof(km));
        km.base.vtbl = &k_ki1325_vtbl_;
        km.count = 2;
        ki1325_init_row_(&km.rows[0], 1u, 11u);
        ki1325_init_row_(&km.rows[1], 2u, 22u);

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui, &doc) == LNV_OK);
        memset(&elog, 0, sizeof(elog));
        idesc.model = &km.base;
        idesc.on_eval_error = pb_err_cb_;
        idesc.user = &elog;
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
        pb_step_(ui, 16 * LNV_NS_PER_MS);
        root = lnv_layout_instance_root(inst);
        r0_saved = lnv_node_first_child(ui, root);

        /* Phase 0 fails subscribe on param-backed rows[1].name once; Phase 1 fails direct TWOWAY rows[1].note once. */
        km.fail_sub_once_path = (phase == 0) ? "rows[1].name" : "rows[1].note";
        km.fail_sub_hits = 0u;

        /* Swap rows[0] and rows[1] so k1 moves 0 -> 1 and hits the injected subscribe failure once. */
        {
            Ki1325Row_ tmp = km.rows[0];
            km.rows[0] = km.rows[1];
            km.rows[1] = tmp;
        }
        ki1325_notify_(&km, "rows");
        LNV_CHECK_EQ_U64(km.fail_sub_hits, 1u);
        LNV_CHECK_EQ_U64(elog.count, 1u);

        /* As long as it goes on failing, it is tried again in each update, but that is told only once. */
        for (step = 0; step < 4; ++step) {
            km.fail_sub_once_path = (phase == 0) ? "rows[1].name" : "rows[1].note";
            pb_step_(ui, (20 + step) * LNV_NS_PER_MS);
            LNV_CHECK_EQ_U64(km.fail_sub_hits, 2u + (uint32_t)step);
        }
        LNV_CHECK_EQ_U64(elog.count, 1u);

        /* Next update retries subscription via the wait queue without destroying the moved row. */
        pb_step_(ui, 32 * LNV_NS_PER_MS);
        pb_step_(ui, 48 * LNV_NS_PER_MS);
        r1 = lnv_node_next_sibling(ui, lnv_node_first_child(ui, root));
        LNV_CHECK_EQ_U64(r1.id, r0_saved.id);
        hdr = lnv_ui_find(ui, r1, "hdr");
        note = lnv_ui_find(ui, r1, "note");

        /* Mutate BOTH rows[1].name and rows[1].note -> moved row must still track both! */
        snprintf(km.rows[1].name, sizeof(km.rows[1].name), "RETRY_OK_%d", phase);
        snprintf(km.rows[1].note, sizeof(km.rows[1].note), "NOTE_OK_%d", phase);
        ki1325_notify_(&km, "rows[1].name");
        ki1325_notify_(&km, "rows[1].note");
        pb_step_(ui, 64 * LNV_NS_PER_MS);
        LNV_CHECK(pb_text_eq_(ui, hdr, phase == 0 ? "1:RETRY_OK_0" : "1:RETRY_OK_1"));
        LNV_CHECK(pb_text_eq_(ui, note, phase == 0 ? "NOTE_OK_0" : "NOTE_OK_1"));

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        inst = NULL; doc = NULL; ui = NULL; ctx = NULL;
    }
}

/* A property bound itself, and through one, two and three components: always the same, for each type and for values of the wrong type
 * as well. (The name of an Enum used to get lost on the way to the second component.) */
static void test_pb_same_as_direct(void)
{
    static const struct {
        const char *prop;
        const char *type;
    } k_props[] = {
        {"text", "String"},       {"opacity", "Float"},     {"width", "Length"}, {"background", "Brush"},
        {"foreground", "Color"},  {"enabled", "Bool"},      {"maxLines", "Int32"}, {"textAlign", "Enum"},
        {"visibility", "Enum"},   {"dropActions", "Flags"},
    };
    LnvValue vals[14];
    size_t nv = 0u, i, j, k;
    vals[nv++] = pb_str_("center");
    vals[nv++] = pb_str_("end");
    vals[nv++] = pb_str_("collapsed");
    vals[nv++] = pb_str_("hidden");
    vals[nv++] = pb_str_("#ff000080");
    vals[nv++] = pb_str_("copy");
    vals[nv++] = pb_str_("12");
    vals[nv++] = pb_str_("");
    vals[nv++] = pb_i32_(2);
    vals[nv++] = pb_i32_(-1);
    vals[nv++] = pb_i32_(99);
    vals[nv++] = pb_bool_(true);
    vals[nv++] = pb_bool_(false);
    vals[nv++] = pb_color_(1u, 2u, 3u, 200u);
    for (i = 0u; i < sizeof(k_props) / sizeof(k_props[0]); ++i) {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvStore *st = NULL;
        LnvLayoutDoc *doc = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        LnvPropId pid = 0u;
        char lib[900], src[500];
        const char *t = k_props[i].type;
        snprintf(lib, sizeof(lib),
                 "--! lnvl 1\n{ Library;\n"
                 "  { Component; name = \"A\"; params = { x = \"%s\" }; { Text; %s = param \"x\"; }; };\n"
                 "  { Component; name = \"B\"; params = { y = \"%s\" }; { A; x = param \"y\"; }; };\n"
                 "  { Component; name = \"C\"; params = { z = \"%s\" }; { B; y = param \"z\"; }; };\n"
                 "}\n", t, k_props[i].prop, t, t);
        snprintf(src, sizeof(src),
                 "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" };\n"
                 "  { Text; %s = bind \"v\"; };\n  { A; x = bind \"v\"; };\n  { B; y = bind \"v\"; };\n  { C; z = bind \"v\"; };\n"
                 "}\n", k_props[i].prop);
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
        LNV_REQUIRE(lnv_ui_find_property(ui, k_props[i].prop, &pid) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", lib, src, &doc) == LNV_OK);
        idesc.model = lnv_store_model(st);
        LNV_REQUIRE(lnv_layout_instantiate(ui, doc, &idesc, &inst) == LNV_OK);
        for (j = 0u; j < 2u * nv; ++j) {
            LnvNode n = lnv_node_first_child(ui, lnv_layout_instance_root(inst));
            LnvValue want, got;
            LNV_CHECK_OK(lnv_store_set(st, "v", &vals[(j * 5u + j / nv) % nv]));
            pb_step_(ui, (int64_t)(j + 1u) * 16 * LNV_NS_PER_MS);
            LNV_CHECK_OK(lnv_node_get(ui, n, pid, &want));
            for (k = 1u; k < 4u; ++k) {
                bool same;
                n = lnv_node_next_sibling(ui, n);
                LNV_CHECK_OK(lnv_node_get(ui, n, pid, &got));
                same = got.type == want.type;
                if (same && want.type == LNV_VALUE_STRING) {
                    same = got.u.str.len == want.u.str.len && memcmp(got.u.str.ptr, want.u.str.ptr, want.u.str.len) == 0;
                } else if (same && want.type == LNV_VALUE_BRUSH) {
                    same = got.u.brush.kind == want.u.brush.kind && memcmp(&got.u.brush.color, &want.u.brush.color, 4u) == 0;
                } else if (same && want.type == LNV_VALUE_COLOR) {
                    same = memcmp(&got.u.color, &want.u.color, 4u) == 0;
                } else if (same && want.type == LNV_VALUE_BOOL) {
                    same = got.u.b == want.u.b;
                } else if (same && want.type == LNV_VALUE_LENGTH) {
                    same = got.u.length.unit == want.u.length.unit && got.u.length.value == want.u.length.value;
                } else if (same) {
                    same = got.u.bits == want.u.bits;   /* Int32, Enum, Flags, Float */
                }
                if (!same) {
                    lnv_test_failf(__FILE__, __LINE__, "%s, value %u, through %u components: not the same as without",
                                   k_props[i].prop, (unsigned)((j * 5u + j / nv) % nv), (unsigned)k);
                }
            }
        }
        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(doc);
        lnv_store_destroy(st);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

/* ==== 18. RFC-0044 §7 #18 (Bug #2): deep component nesting stays well under 1 MB stack ======= */

static void test_pb_deep_nesting_stack(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvStore *st = NULL;
    LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    const char *lang = "en";
    LnvValue v;
    int i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_store_create(ctx, NULL, &st) == LNV_OK);
    v = pb_str_("deep0"); LNV_REQUIRE(lnv_store_set(st, "m.t", &v) == LNV_OK);
    hooks.resolve_tr = pb_tr_cb_;
    hooks.user = &lang;
    idesc.model = lnv_store_model(st);
    idesc.hooks = &hooks;

    /* Part A: 240-level direct COMPONENT_REF chain (near LNVL_MAX_NESTING_DEPTH=256):
     * build, model update, hot reload (preserved in place), and retranslate. */
    {
        LnvStrBuf lib, ui1, ui2;
        LnvLayoutDoc *d1 = NULL, *d2 = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvNode leaf_before, leaf_after;

        lnv_strbuf_init(&lib, lnv_default_allocator());
        LNV_REQUIRE(lnv_strbuf_append_cstr(&lib, "--! lnvl 1\n{ Library;\n") == LNV_OK);
        LNV_REQUIRE(lnv_strbuf_append_cstr(&lib,
            "  { Component; name = \"D0\"; params = { t = \"String\" }; { Text; id = \"leaf\"; text = param \"t\"; }; };\n") == LNV_OK);
        for (i = 1; i <= 240; ++i) {
            LNV_REQUIRE(lnv_strbuf_appendf(&lib,
                "  { Component; name = \"D%d\"; params = { t = \"String\" }; { D%d; t = param \"t\"; }; };\n",
                i, i - 1) == LNV_OK);
        }
        LNV_REQUIRE(lnv_strbuf_append_cstr(&lib, "}\n") == LNV_OK);

        lnv_strbuf_init(&ui1, lnv_default_allocator());
        LNV_REQUIRE(lnv_strbuf_append_cstr(&ui1,
            "--! lnvl 1\n{ Column; uses = { \"res://deep.lnvl\" };\n"
            "  { D240; id = \"top\"; t = bind { \"m.t\", fallback = tr(\"deep.fb1\") }; };\n}\n") == LNV_OK);
        lnv_strbuf_init(&ui2, lnv_default_allocator());
        LNV_REQUIRE(lnv_strbuf_append_cstr(&ui2,
            "--! lnvl 1\n{ Column; uses = { \"res://deep.lnvl\" };\n"
            "  { D240; id = \"top\"; t = bind { \"m.missing\", fallback = tr(\"deep.fb2\") }; };\n}\n") == LNV_OK);

        LNV_REQUIRE(pb_load_doc_(ctx, "deep.lnvl", lnv_strbuf_cstr(&lib), lnv_strbuf_cstr(&ui1), &d1) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "deep.lnvl", lnv_strbuf_cstr(&lib), lnv_strbuf_cstr(&ui2), &d2) == LNV_OK);

        LNV_REQUIRE(lnv_layout_instantiate(ui, d1, &idesc, &inst) == LNV_OK);
        pb_step_(ui, 16 * LNV_NS_PER_MS);
        leaf_before = lnv_ui_find(ui, lnv_layout_instance_root(inst), "top");
        LNV_REQUIRE(!lnv_node_is_null(leaf_before));
        LNV_CHECK(pb_text_eq_(ui, leaf_before, "deep0"));

        v = pb_str_("deep1"); LNV_REQUIRE(lnv_store_set(st, "m.t", &v) == LNV_OK);
        pb_step_(ui, 32 * LNV_NS_PER_MS);
        LNV_CHECK(pb_text_eq_(ui, leaf_before, "deep1"));

        /* Hot reload preserves widget across all 240 component frames! */
        LNV_CHECK_OK(lnv_layout_apply_patch(inst, d2, NULL));
        pb_step_(ui, 48 * LNV_NS_PER_MS);
        leaf_after = lnv_ui_find(ui, lnv_layout_instance_root(inst), "top");
        LNV_CHECK_EQ_U64(leaf_after.id, leaf_before.id);
        LNV_CHECK(pb_text_eq_(ui, leaf_after, "en:deep.fb2"));

        /* Retranslate across all 240 component frames! */
        lang = "ja";
        LNV_CHECK_OK(lnv_layout_instance_retranslate(inst));
        LNV_CHECK(pb_text_eq_(ui, leaf_after, "ja:deep.fb2"));

        /* Patch back to d1 and verify tracking resumes! */
        LNV_CHECK_OK(lnv_layout_apply_patch(inst, d1, NULL));
        pb_step_(ui, 64 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_ui_find(ui, lnv_layout_instance_root(inst), "top").id, leaf_before.id);
        LNV_CHECK(pb_text_eq_(ui, leaf_before, "deep1"));

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(d2);
        lnv_layout_doc_release(d1);
        lnv_strbuf_destroy(&ui2);
        lnv_strbuf_destroy(&ui1);
        lnv_strbuf_destroy(&lib);
    }

    /* Part B: 100-level widget-wrapping-component tree (depth ~202 inside recursive build/patch/retranslate). */
    {
        LnvStrBuf lib, ui1, ui2;
        LnvLayoutDoc *d1 = NULL, *d2 = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvNode leaf_before, leaf_after;

        lang = "en";
        lnv_strbuf_init(&lib, lnv_default_allocator());
        LNV_REQUIRE(lnv_strbuf_append_cstr(&lib, "--! lnvl 1\n{ Library;\n") == LNV_OK);
        LNV_REQUIRE(lnv_strbuf_append_cstr(&lib,
            "  { Component; name = \"W0\"; params = { t = \"String\" }; { Text; id = \"wleaf\"; text = param \"t\"; }; };\n") == LNV_OK);
        for (i = 1; i <= 100; ++i) {
            LNV_REQUIRE(lnv_strbuf_appendf(&lib,
                "  { Component; name = \"W%d\"; params = { t = \"String\" }; { Column; { W%d; t = param \"t\"; }; }; };\n",
                i, i - 1) == LNV_OK);
        }
        LNV_REQUIRE(lnv_strbuf_append_cstr(&lib, "}\n") == LNV_OK);

        lnv_strbuf_init(&ui1, lnv_default_allocator());
        LNV_REQUIRE(lnv_strbuf_append_cstr(&ui1,
            "--! lnvl 1\n{ Column; uses = { \"res://wdeep.lnvl\" };\n"
            "  { W100; id = \"wtop\"; t = bind { \"m.t\", fallback = tr(\"w.fb1\") }; };\n}\n") == LNV_OK);
        lnv_strbuf_init(&ui2, lnv_default_allocator());
        LNV_REQUIRE(lnv_strbuf_append_cstr(&ui2,
            "--! lnvl 1\n{ Column; uses = { \"res://wdeep.lnvl\" };\n"
            "  { W100; id = \"wtop\"; t = bind { \"m.missing\", fallback = tr(\"w.fb2\") }; };\n}\n") == LNV_OK);

        LNV_REQUIRE(pb_load_doc_(ctx, "wdeep.lnvl", lnv_strbuf_cstr(&lib), lnv_strbuf_cstr(&ui1), &d1) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "wdeep.lnvl", lnv_strbuf_cstr(&lib), lnv_strbuf_cstr(&ui2), &d2) == LNV_OK);

        LNV_REQUIRE(lnv_layout_instantiate(ui, d1, &idesc, &inst) == LNV_OK);
        pb_step_(ui, 80 * LNV_NS_PER_MS);
        leaf_before = lnv_ui_find(ui, lnv_layout_instance_root(inst), "wleaf");
        LNV_REQUIRE(!lnv_node_is_null(leaf_before));
        LNV_CHECK(pb_text_eq_(ui, leaf_before, "deep1"));

        LNV_CHECK_OK(lnv_layout_apply_patch(inst, d2, NULL));
        pb_step_(ui, 96 * LNV_NS_PER_MS);
        leaf_after = lnv_ui_find(ui, lnv_layout_instance_root(inst), "wleaf");
        LNV_CHECK_EQ_U64(leaf_after.id, leaf_before.id);
        LNV_CHECK(pb_text_eq_(ui, leaf_after, "en:w.fb2"));

        lang = "de";
        LNV_CHECK_OK(lnv_layout_instance_retranslate(inst));
        LNV_CHECK(pb_text_eq_(ui, leaf_after, "de:w.fb2"));

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(d2);
        lnv_layout_doc_release(d1);
        lnv_strbuf_destroy(&ui2);
        lnv_strbuf_destroy(&ui1);
        lnv_strbuf_destroy(&lib);
    }

    lnv_store_destroy(st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 19. Bug #5 + §7 #11: failed component hot reload keeps retranslate/set_model consistent == */

static void test_pb_patch_fail_frame_consistency(void)
{
    static const char k_lib[] =
        "--! lnvl 1\n{ Library;\n"
        "  { Component; name = \"Card\";\n"
        "    params = { a = { type = \"String\", default = tr(\"def.a\") }, b = \"String\", bg = { type = \"Color\", default = \"#112233\" } };\n"
        "    { Column;\n"
        "      style = style { background = param \"bg\"; };\n"
        "      { Slot; };\n"
        "      { Text; id = \"ta\"; text = param \"a\"; };\n"
        "      { Text; id = \"tb\"; text = bind \"param.b .. '!'\"; };\n"
        "    };\n"
        "  };\n"
        "  { Component; name = \"SingleWrap\"; params = { a = \"String\" };\n"
        "    { ScrollView; { Slot; }; };\n"
        "  };\n"
        "}\n";
    static const char k_ui_v1[] =
        "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { Card; id = \"c\"; a = bind { \"m.miss\", fallback = tr(\"fb.v1\") }; b = bind \"m.b1\"; bg = bind \"m.bg1\";\n"
        "    { Text; id = \"sl\"; text = tr(\"sl.v1\"); };\n"
        "  };\n"
        "  { SingleWrap; id = \"sw\"; a = bind \"m.b1\"; { Text; id = \"st\"; text = tr(\"st.v1\"); }; };\n"
        "}\n";
    static const char k_ui_bad_child[] =
        "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { Card; id = \"c\"; a = bind { \"m.miss\", fallback = tr(\"fb.v2\") }; b = bind \"m.b2\"; bg = bind \"m.bg2\";\n"
        "    { Text; id = \"sl\"; text = tr(\"sl.v2\"); };\n"
        "    { Calendar; id = \"bad\"; };\n"
        "  };\n"
        "  { SingleWrap; id = \"sw\"; a = bind \"m.b2\"; { Text; id = \"st\"; text = tr(\"st.v2\"); }; };\n"
        "}\n";
    static const char k_ui_bad_single[] =
        "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { Card; id = \"c\"; a = bind { \"m.miss\", fallback = tr(\"fb.v1\") }; b = bind \"m.b1\"; bg = bind \"m.bg1\";\n"
        "    { Text; id = \"sl\"; text = tr(\"sl.v1\"); };\n"
        "  };\n"
        "  { SingleWrap; id = \"sw\"; a = bind \"m.b2\";\n"
        "    { Text; id = \"st\"; text = tr(\"st.v2\"); };\n"
        "    { Text; id = \"st2\"; text = \"extra\"; };\n"
        "  };\n"
        "}\n";
    static const char k_ui_v2[] =
        "--! lnvl 1\n{ Column; uses = { \"res://lib.lnvl\" };\n"
        "  { Card; id = \"c\"; a = bind { \"m.miss\", fallback = tr(\"fb.v2\") }; b = bind \"m.b2\"; bg = bind \"m.bg2\";\n"
        "    { Text; id = \"sl\"; text = tr(\"sl.v2\"); };\n"
        "  };\n"
        "  { SingleWrap; id = \"sw\"; a = bind \"m.b2\"; { Text; id = \"st\"; text = tr(\"st.v2\"); }; };\n"
        "}\n";

    /* Part A: deterministic child failures (unknown widget in Slot & single-child overflow). */
    {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvStore *s1 = NULL, *s2 = NULL;
        LnvLayoutDoc *d1 = NULL, *dbad = NULL, *dsingle = NULL, *d2 = NULL;
        LnvLayoutInstance *inst = NULL;
        LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
        LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
        PbErrLog_ elog;
        const char *lang = "en";
        LnvNode root;
        LnvValue v;

        memset(&elog, 0, sizeof(elog));
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_store_create(ctx, NULL, &s1) == LNV_OK);
        LNV_REQUIRE(lnv_store_create(ctx, NULL, &s2) == LNV_OK);
        v = pb_str_("B1"); LNV_REQUIRE(lnv_store_set(s1, "m.b1", &v) == LNV_OK);
        v = pb_str_("B2"); LNV_REQUIRE(lnv_store_set(s1, "m.b2", &v) == LNV_OK);
        v = pb_color_(0x10u, 0x20u, 0x30u, 0xFFu); LNV_REQUIRE(lnv_store_set(s1, "m.bg1", &v) == LNV_OK);
        v = pb_color_(0x40u, 0x50u, 0x60u, 0xFFu); LNV_REQUIRE(lnv_store_set(s1, "m.bg2", &v) == LNV_OK);
        v = pb_str_("S2B1"); LNV_REQUIRE(lnv_store_set(s2, "m.b1", &v) == LNV_OK);
        v = pb_str_("S2B2"); LNV_REQUIRE(lnv_store_set(s2, "m.b2", &v) == LNV_OK);
        v = pb_color_(0x70u, 0x80u, 0x90u, 0xFFu); LNV_REQUIRE(lnv_store_set(s2, "m.bg1", &v) == LNV_OK);
        v = pb_color_(0xA0u, 0xB0u, 0xC0u, 0xFFu); LNV_REQUIRE(lnv_store_set(s2, "m.bg2", &v) == LNV_OK);

        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui_v1, &d1) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui_bad_child, &dbad) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui_bad_single, &dsingle) == LNV_OK);
        LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui_v2, &d2) == LNV_OK);

        hooks.resolve_tr = pb_tr_cb_;
        hooks.user = &lang;
        idesc.model = lnv_store_model(s1);
        idesc.hooks = &hooks;
        idesc.on_eval_error = pb_err_cb_;
        idesc.user = &elog;
        LNV_REQUIRE(lnv_layout_instantiate(ui, d1, &idesc, &inst) == LNV_OK);
        pb_step_(ui, 16 * LNV_NS_PER_MS);
        root = lnv_layout_instance_root(inst);

        /* Single-child Slot overflow rejected in Phase 0: sw stays completely untouched on v1! */
        LNV_CHECK_EQ_INT(lnv_layout_apply_patch(inst, dsingle, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "sw/st"), "en:st.v1"));

        /* Mid-child failure inside Card's Slot BEFORE ta/tb are patched (Bug #5 scenario):
         * Card root & sl are on v2/new_frames while ta/tb/sw are still on v1/old_frames! */
        LNV_CHECK_EQ_INT(lnv_layout_apply_patch(inst, dbad, NULL), LNV_ERR_NOT_FOUND);
        lang = "fr";
        LNV_CHECK_OK(lnv_layout_instance_retranslate(inst));
        LNV_CHECK_EQ_U64(elog.count, 0u);
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/sl"), "fr:sl.v2"));
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/ta"), "fr:fb.v1"));
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "sw/st"), "fr:st.v1"));

        LNV_CHECK_OK(lnv_layout_instance_set_model(inst, lnv_store_model(s2)));
        pb_step_(ui, 32 * LNV_NS_PER_MS);
        /* Card root uses new_frames (m.bg2), unpatched tb uses old_frames (m.b1) — zero wrong frames! */
        LNV_CHECK(pb_bg_rgb_(ui, lnv_ui_find(ui, root, "c"), 0xA0u, 0xB0u, 0xC0u));
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/tb"), "S2B1!"));

        /* Retry with valid v2 converges completely and frees all old frames! */
        LNV_CHECK_OK(lnv_layout_apply_patch(inst, d2, NULL));
        pb_step_(ui, 48 * LNV_NS_PER_MS);
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/ta"), "fr:fb.v2"));
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/tb"), "S2B2!"));
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/sl"), "fr:sl.v2"));
        LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "sw/st"), "fr:st.v2"));
        LNV_CHECK_EQ_U64(elog.count, 0u);

        lnv_layout_instance_destroy(inst);
        lnv_layout_doc_release(d2);
        lnv_layout_doc_release(dsingle);
        lnv_layout_doc_release(dbad);
        lnv_layout_doc_release(d1);
        lnv_store_destroy(s2);
        lnv_store_destroy(s1);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }

    /* Part B: OOM sweep across EVERY allocation point in lnv_layout_apply_patch on component trees! */
    {
        int64_t at;
        uint32_t saw_fail = 0u;
        for (at = 0; at < 160; ++at) {
            PbAllocCtx_ ta;
            LnvAllocator al;
            LnvContextDesc cd = lnv_context_desc_default();
            LnvContext *ctx = NULL, *sctx = NULL;
            LnvUi *ui = NULL;
            LnvStore *s1 = NULL, *s2 = NULL;
            LnvLayoutDoc *d1 = NULL, *d2 = NULL, *eph = NULL;
            LnvLayoutInstance *inst = NULL;
            LnvLayoutResolveHooks hooks = lnv_layout_resolve_hooks_default();
            LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
            PbErrLog_ elog;
            const char *lang = "en";
            LnvNode root;
            LnvValue v;
            LnvResult pr;

            memset(&elog, 0, sizeof(elog));
            pb_alloc_init_(&ta, &al);
            LNV_REQUIRE(lnv_context_create(&cd, &sctx) == LNV_OK);
            cd.allocator = &al;
            LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
            LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
            LNV_REQUIRE(lnv_store_create(sctx, NULL, &s1) == LNV_OK);
            LNV_REQUIRE(lnv_store_create(sctx, NULL, &s2) == LNV_OK);
            v = pb_str_("B1"); LNV_REQUIRE(lnv_store_set(s1, "m.b1", &v) == LNV_OK);
            v = pb_str_("B2"); LNV_REQUIRE(lnv_store_set(s1, "m.b2", &v) == LNV_OK);
            v = pb_color_(0x10u, 0x20u, 0x30u, 0xFFu); LNV_REQUIRE(lnv_store_set(s1, "m.bg1", &v) == LNV_OK);
            v = pb_color_(0x40u, 0x50u, 0x60u, 0xFFu); LNV_REQUIRE(lnv_store_set(s1, "m.bg2", &v) == LNV_OK);
            v = pb_str_("S2B1"); LNV_REQUIRE(lnv_store_set(s2, "m.b1", &v) == LNV_OK);
            v = pb_str_("S2B2"); LNV_REQUIRE(lnv_store_set(s2, "m.b2", &v) == LNV_OK);
            v = pb_color_(0x70u, 0x80u, 0x90u, 0xFFu); LNV_REQUIRE(lnv_store_set(s2, "m.bg1", &v) == LNV_OK);
            v = pb_color_(0xA0u, 0xB0u, 0xC0u, 0xFFu); LNV_REQUIRE(lnv_store_set(s2, "m.bg2", &v) == LNV_OK);

            LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui_v1, &d1) == LNV_OK);
            LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui_v2, &d2) == LNV_OK);
            LNV_REQUIRE(pb_load_doc_(ctx, "lib.lnvl", k_lib, k_ui_v2, &eph) == LNV_OK);
            hooks.resolve_tr = pb_tr_cb_;
            hooks.user = &lang;
            idesc.model = lnv_store_model(s1);
            idesc.hooks = &hooks;
            idesc.on_eval_error = pb_err_cb_;
            idesc.user = &elog;
            LNV_REQUIRE(lnv_layout_instantiate(ui, d1, &idesc, &inst) == LNV_OK);
            pb_step_(ui, 16 * LNV_NS_PER_MS);

            ta.fail_after = at;
            ta.failed = false;
            pr = lnv_layout_apply_patch(inst, eph, NULL);
            ta.fail_after = -1;
            lnv_layout_doc_release(eph);

            if (pr != LNV_OK) {
                saw_fail++;
                LNV_CHECK_EQ_INT(pr, LNV_ERR_OUT_OF_MEMORY);
                lang = "de";
                LNV_CHECK_OK(lnv_layout_instance_retranslate(inst));
                LNV_CHECK_EQ_U64(elog.count, 0u);
                LNV_CHECK_OK(lnv_layout_instance_set_model(inst, lnv_store_model(s2)));
                pb_step_(ui, 32 * LNV_NS_PER_MS);
                LNV_CHECK_OK(lnv_layout_apply_patch(inst, d2, NULL));
            } else {
                lang = "de";
                LNV_CHECK_OK(lnv_layout_instance_retranslate(inst));
                LNV_CHECK_OK(lnv_layout_instance_set_model(inst, lnv_store_model(s2)));
            }
            pb_step_(ui, 48 * LNV_NS_PER_MS);
            root = lnv_layout_instance_root(inst);
            LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/ta"), "de:fb.v2"));
            LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/tb"), "S2B2!"));
            LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "c/sl"), "de:sl.v2"));
            LNV_CHECK(pb_text_eq_(ui, lnv_ui_find(ui, root, "sw/st"), "de:st.v2"));
            LNV_CHECK_EQ_U64(elog.count, 0u);

            lnv_layout_instance_destroy(inst);
            lnv_layout_doc_release(d2);
            lnv_layout_doc_release(d1);
            lnv_ui_destroy(ui);
            LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
            lnv_context_destroy(ctx);
            lnv_store_destroy(s2);
            lnv_store_destroy(s1);
            LNV_CHECK_EQ_U64(lnv_context_live_objects(sctx), 0u);
            lnv_context_destroy(sctx);
            if (pr == LNV_OK && !ta.failed) break;
        }
        LNV_CHECK(saw_fail > 5u && at < 160);
    }
}

LNV_TEST_SUITE(layout_param_binding) = {
    { "layout.runtime.param_bind.sources_and_errors", test_pb_sources_and_errors },
    { "layout.runtime.param_bind.all_usages_three_levels", test_pb_all_usages_three_levels },
    { "layout.runtime.param_bind.glitch_free_same_path", test_pb_glitch_free_same_path },
    { "layout.runtime.param_bind.twoway_and_readonly", test_pb_twoway_and_readonly },
    { "layout.runtime.param_bind.onetime_and_rebuild", test_pb_onetime_and_rebuild },
    { "layout.runtime.param_bind.repeat_scoping_and_reorder", test_pb_repeat_scoping_and_reorder },
    { "layout.runtime.param_bind.inside_slot", test_pb_inside_slot },
    { "layout.runtime.param_bind.limits", test_pb_limits },
    { "layout.runtime.param_bind.hot_reload_equivalence_and_state", test_pb_hot_reload_equivalence_and_state },
    { "layout.runtime.param_bind.retranslate_and_set_model", test_pb_retranslate_and_set_model },
    { "layout.runtime.param_bind.oom_sweep", test_pb_oom_sweep },
    { "layout.runtime.param_bind.binary_lnvlb_equivalence", test_pb_binary_lnvlb_equivalence },
    { "layout.runtime.param_bind.inline_style_reactive", test_pb_inline_style_reactive },
    { "layout.runtime.param_bind.destroy_reentry_and_owner_node", test_pb_destroy_reentry_and_owner_node },
    { "layout.runtime.ki1325_repeat_keyed_reorder", test_ki1325_repeat_keyed_reorder },
    { "layout.runtime.param_bind.tr_param_in_concat", test_pb_tr_param_in_concat },
    { "layout.runtime.param_bind.keyed_row_subscribe_retry", test_pb_keyed_row_subscribe_retry },
    { "layout.runtime.param_bind.same_as_direct", test_pb_same_as_direct },
    { "layout.runtime.param_bind.deep_nesting_stack", test_pb_deep_nesting_stack },
    { "layout.runtime.param_bind.patch_fail_frame_consistency", test_pb_patch_fail_frame_consistency },
};
LNV_TEST_SUITE_COUNT(layout_param_binding);
