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
    bool                failed;
} PbAllocCtx_;

static void *pb_alloc_(void *u, size_t sz, size_t al)
{
    PbAllocCtx_ *c = (PbAllocCtx_ *)u;
    if (c->fail_after >= 0) {
        if (c->fail_after == 0) {
            c->failed = true;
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
};
LNV_TEST_SUITE_COUNT(layout_param_binding);
