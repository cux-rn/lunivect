/*
 * What RFC-0038 adds to layouts: fontFeatures from a binding, and lnv_layout_instance_retranslate (T5-OPUS-N).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "test_font_features_cases.h"
#include "lunivect/layout.h"
#include "lunivect/ui_pro.h"
#include "lnvl_binary.h"
#include "lnvl_sema.h"
#include "lnvl_syntax.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct LtErr_ {
    int count;
    LnvPropId prop;
    LnvResult error;
    char message[160];
} LtErr_;

/* A model that counts who asks for what. */
typedef struct LtModel_ {
    LnvModel base;
    LnvModel *inner;
    int gets;
    int gets_plain; /* of the path "plain" */
} LtModel_;

typedef struct LtEnv_ {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvStore *store;
    LnvUi *ui;
    LnvLayoutDoc *doc;
    LnvLayoutInstance *inst;
    LnvLayoutResolveHooks hooks;
    LtErr_ err;
    int64_t t;
    LtModel_ model;
    /* The language, what the application does in resolve_tr, and a key that goes wrong. */
    const char *lang;
    int tr_calls;
    const char *bad_key;
    LnvResult bad_result;
    void (*in_callback)(struct LtEnv_ *e);
    LnvResult seen;
} LtEnv_;

static void lt_on_error_(void *user, LnvNode node, LnvPropId prop, LnvResult error, const char *message)
{
    LtErr_ *r = &((LtEnv_ *)user)->err;
    LNV_UNUSED(node);
    r->count++;
    r->prop = prop;
    r->error = error;
    (void)snprintf(r->message, sizeof(r->message), "%s", message != NULL ? message : "");
}

static LnvResult lt_model_get_(LnvModel *m, const char *path, LnvValue *out)
{
    LtModel_ *lm = (LtModel_ *)m;
    lm->gets++;
    if (strcmp(path, "plain") == 0) lm->gets_plain++;
    return lm->inner->vtbl->get(lm->inner, path, out);
}

static LnvResult lt_model_set_(LnvModel *m, const char *path, const LnvValue *v)
{
    LtModel_ *lm = (LtModel_ *)m;
    return lm->inner->vtbl->set(lm->inner, path, v);
}

static LnvResult lt_model_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token)
{
    LtModel_ *lm = (LtModel_ *)m;
    return lm->inner->vtbl->subscribe(lm->inner, path, fn, user, out_token);
}

static void lt_model_unsub_(LnvModel *m, uint64_t token)
{
    LtModel_ *lm = (LtModel_ *)m;
    lm->inner->vtbl->unsubscribe(lm->inner, token);
}

static const LnvModelVtbl lt_model_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl), lt_model_get_, lt_model_set_, lt_model_sub_, lt_model_unsub_};

/* "key" in the language "de" is "de:key", with arguments "de:key(7,x)". */
static LnvResult lt_resolve_tr_(void *user, const char *key, const LnvValue *args, uint32_t arg_count, LnvStrBuf *out)
{
    LtEnv_ *e = (LtEnv_ *)user;
    char buf[64];
    uint32_t i;
    LnvResult r;
    e->tr_calls++;
    if (e->in_callback != NULL) e->in_callback(e);
    r = lnv_strbuf_append(out, lnv_str_make(e->lang, strlen(e->lang)));
    if (r == LNV_OK) r = lnv_strbuf_append_char(out, ':');
    if (r == LNV_OK) r = lnv_strbuf_append(out, lnv_str_make(key, strlen(key)));
    if (r != LNV_OK) return r;
    if (e->bad_key != NULL && strcmp(key, e->bad_key) == 0) {
        if (e->bad_result != LNV_OK) return e->bad_result;
        return lnv_strbuf_append(out, lnv_str_make("\0x", 2u));
    }
    for (i = 0u; i < arg_count; ++i) {
        if (args[i].type == LNV_VALUE_STRING) {
            (void)snprintf(buf, sizeof(buf), "%c%.*s", i == 0u ? '(' : ',', (int)args[i].u.str.len, args[i].u.str.ptr);
        } else if (args[i].type == LNV_VALUE_INT32) {
            (void)snprintf(buf, sizeof(buf), "%c%d", i == 0u ? '(' : ',', (int)args[i].u.i);
        } else {
            (void)snprintf(buf, sizeof(buf), "%c?", i == 0u ? '(' : ',');
        }
        r = lnv_strbuf_append(out, lnv_str_make(buf, strlen(buf)));
        if (r != LNV_OK) return r;
    }
    return arg_count > 0u ? lnv_strbuf_append_char(out, ')') : LNV_OK;
}

/* The components for `uses`: one file, for the loader and for the compiler. */
static const char lt_lib_[] =
    "--! lnvl 1\n"
    "{ Library;\n"
    "  { Component; name = \"Inner\";\n"
    "    params = { label = \"String\", extra = { type = \"String\", default = tr(\"extra\") }, fixed = { type = \"String\", default = \"F\" } };\n"
    "    { Column;\n"
    "      { Text; id = \"p\"; text = param \"label\"; };\n"
    "      { Text; id = \"expr\"; text = bind \"fmt('<{0}>', param.label)\"; };\n"
    "      { Text; id = \"extra\"; text = param \"extra\"; };\n"
    "      { Text; id = \"tr\"; text = tr(\"in\", param \"label\"); };\n"
    "      { Text; id = \"trb\"; text = tr(\"inb\", bind \"param.label\"); };\n"
    "      { Text; id = \"fixed\"; text = bind \"fmt('{0}{1}', param.fixed, plain)\"; };\n"
    "      { Text; id = \"once\"; text = bind { \"param.label\", mode = \"onetime\" }; };\n"
    "      { Text; id = \"german\"; text = tr(\"w\"); when = bind \"param.extra == 'de:extra'\"; };\n"
    "      { Slot; };\n"
    "    };\n"
    "  };\n"
    "  { Component; name = \"Shown\"; params = { label = \"String\" };\n"
    "    { Column; { Text; id = \"text\"; text = \"x\"; when = bind \"fmt('<{0}>', param.label) ~= '<>'\"; }; };\n"
    "  };\n"
    "  { Component; name = \"Outer\"; params = { title = \"String\" };\n"
    "    { Inner; label = param \"title\"; };\n"
    "  };\n"
    "  { Component; name = \"Wrap\"; params = { fixed2 = { type = \"String\", default = \"G\" }, title = \"String\" };\n"
    "    { Column; { Inner; id = \"in\"; label = param \"title\"; extra = param \"fixed2\"; }; { Text; id = \"own\"; text = param \"title\"; }; };\n"
    "  };\n"
    "}\n";

static LnvResult lt_fs_open_(void *user, const char *path, LnvFile **out)
{
    if (strcmp(path, "lib.lnvl") != 0) return LNV_ERR_NOT_FOUND;
    *(size_t *)user = 0u;
    *out = (LnvFile *)user;
    return LNV_OK;
}

static LnvResult lt_fs_read_(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read)
{
    size_t *pos = (size_t *)user;
    size_t left = sizeof(lt_lib_) - 1u - *pos;
    LNV_UNUSED(file);
    if (size > left) size = left;
    memcpy(dst, lt_lib_ + *pos, size);
    *pos += size;
    *out_read = size;
    return LNV_OK;
}

static LnvResult lt_fs_size_(void *user, LnvFile *file, uint64_t *out)
{
    LNV_UNUSED(user);
    LNV_UNUSED(file);
    *out = sizeof(lt_lib_) - 1u;
    return LNV_OK;
}

static void lt_fs_close_(void *user, LnvFile *file)
{
    LNV_UNUSED(user);
    LNV_UNUSED(file);
}

static bool lt_res_exists_(void *user, const char *path)
{
    LNV_UNUSED(user);
    return strcmp(path, "lib.lnvl") == 0;
}

static LnvResult lt_res_read_(void *user, const char *path, const LnvAllocator *alloc, char **out, size_t *out_len)
{
    LNV_UNUSED(user);
    if (strcmp(path, "lib.lnvl") != 0) return LNV_ERR_NOT_FOUND;
    *out = (char *)lnv_alloc(alloc, sizeof(lt_lib_), 1u);
    if (*out == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(*out, lt_lib_, sizeof(lt_lib_));
    *out_len = sizeof(lt_lib_) - 1u;
    return LNV_OK;
}

static LnvValue lt_str_(const char *s)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = s;
    v.u.str.len = strlen(s);
    return v;
}

static LnvValue lt_int_(int32_t i)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_INT32;
    v.u.i = i;
    return v;
}

static bool lt_init_(LtEnv_ *e)
{
    LnvContextDesc cd = lnv_context_desc_default();
    memset(e, 0, sizeof(*e));
    lnv_tracking_allocator_init(&e->tr, NULL);
    cd.allocator = &e->tr.iface;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &e->ctx) != LNV_OK) return false;
    if (lnv_store_create(e->ctx, NULL, &e->store) != LNV_OK) return false;
    if (lnv_ui_create(e->ctx, NULL, &e->ui) != LNV_OK) return false;
    e->hooks = lnv_layout_resolve_hooks_default();
    e->model.base.vtbl = &lt_model_vtbl_;
    e->model.inner = lnv_store_model(e->store);
    e->lang = "en";
    return lnv_ui_register_builtin_widgets(e->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED |
                                                      LNV_WIDGETS_PRO) == LNV_OK;
}

static LnvResult lt_load_(LtEnv_ *e, const char *src)
{
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvFileSystem fs = lnv_file_system_init();
    size_t pos = 0u;
    LnvResult r;
    fs.open_read = lt_fs_open_;
    fs.read = lt_fs_read_;
    fs.file_size = lt_fs_size_;
    fs.close = lt_fs_close_;
    fs.user = &pos;
    ld.fs = &fs;
    r = lnv_layout_load_text(e->ctx, src, strlen(src), &ld, &e->doc, &diags);
    if (r != LNV_OK && diags != NULL) {
        LnvLayoutDiag d;
        memset(&d, 0, sizeof(d));
        if (lnv_layout_diag_count(diags) > 0u && lnv_layout_diag_get(diags, 0u, &d) == LNV_OK) {
            lnv_test_failf(__FILE__, __LINE__, "%s: %s", d.code, d.message);
        }
    }
    lnv_layout_diag_list_destroy(diags);
    return r;
}

/* The same document by way of a binary file. */
static LnvResult lt_load_binary_(LtEnv_ *e, const char *src)
{
    const LnvAllocator *al = lnv_default_allocator();
    LnvlSemaResResolver res;
    LnvlSemaOptions opts;
    LnvlCst *cst = NULL;
    LnvlSemaDoc *sema = NULL;
    LnvlSemaDiagList *diags = NULL;
    uint8_t *bytes = NULL;
    size_t len = 0u;
    LnvResult r;
    memset(&res, 0, sizeof(res));
    memset(&opts, 0, sizeof(opts));
    res.exists = lt_res_exists_;
    res.read_all = lt_res_read_;
    opts.res_resolver = &res;
    r = lnvl_parse(al, src, strlen(src), LNVL_PARSE_DEFAULT, &cst);
    if (r == LNV_OK) r = lnvl_sema_analyze(al, cst, &opts, &sema, &diags);
    lnvl_sema_diag_list_destroy(diags);
    lnvl_cst_destroy(cst);
    if (r == LNV_OK) r = lnvl_binary_encode(sema, false, al, &bytes, &len);
    lnvl_sema_doc_destroy(sema);
    if (r == LNV_OK) r = lnv_layout_load_binary(e->ctx, bytes, len, NULL, &e->doc, NULL);
    if (bytes != NULL) lnv_free(al, bytes, len, 1u);
    return r;
}

static LnvResult lt_make_(LtEnv_ *e, bool with_model)
{
    LnvLayoutInstantiateDesc id = lnv_layout_instantiate_desc_default();
    id.model = with_model ? &e->model.base : NULL;
    id.hooks = &e->hooks;
    id.on_eval_error = lt_on_error_;
    id.user = e;
    return lnv_layout_instantiate(e->ui, e->doc, &id, &e->inst);
}

static void lt_pump_(LtEnv_ *e)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    e->t += 16 * LNV_NS_PER_MS;
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = e->t;
    LNV_CHECK_OK(lnv_ui_begin_frame(e->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(e->ui));
}

static void lt_done_(LtEnv_ *e)
{
    LnvAllocStats st;
    memset(&st, 0, sizeof(st));
    lnv_layout_instance_destroy(e->inst);
    lnv_layout_doc_release(e->doc);
    lnv_ui_destroy(e->ui);
    lnv_store_destroy(e->store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(e->ctx), 0u);
    lnv_context_destroy(e->ctx);
    lnv_tracking_allocator_stats(&e->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&e->tr);
}

static LnvNode lt_find_(const LtEnv_ *e, const char *path)
{
    LnvNode none = {0u};
    return lnv_ui_find(e->ui, none, path);
}

static bool lt_text_is_(const LtEnv_ *e, const char *path, LnvPropId prop, const char *want)
{
    const char *s = lnv_node_get_string(e->ui, lt_find_(e, path), prop, NULL);
    if (s != NULL && strcmp(s, want) == 0) return true;
    printf("  %s is \"%s\", not \"%s\"\n", path, s != NULL ? s : "(null)", want);
    return false;
}

static void lt_set_(LtEnv_ *e, const char *path, LnvValue v)
{
    LNV_CHECK_OK(lnv_store_set(e->store, path, &v));
}

/* ==== fontFeatures =========================================================================== */

/* A value from a binding that is not a feature list is an error of the binding, and the property keeps what it had
 * (RFC-0038 §2.2). The instance is made also if the first value is wrong already. */
static void test_lt_font_features_from_binding(void)
{
    static const char src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\"; letterSpacing = 1.5; fontFeatures = \"tnum, ss01=2\";\n"
        "  { Text; id = \"one\"; text = \"1\"; fontFeatures = bind \"ff\"; letterSpacing = bind \"ls\"; };\n"
        "  { Text; id = \"two\"; text = \"2\"; fontFeatures = bind { \"ff\", mode = \"twoway\" }; };\n"
        "  { Text; id = \"once\"; text = \"3\"; fontFeatures = bind { \"ff\", mode = \"onetime\", fallback = \"liga=0\" }; };\n"
        "  { Text; id = \"safe\"; text = \"4\"; fontFeatures = bind { \"ff\", fallback = \"zero\" }; };\n"
        "  { Text; id = \"key\"; text = \"5\"; fontFeatures = tr(\"tnum\"); };\n"
        "  { Text; id = \"badkey\"; text = \"6\"; fontFeatures = tr(\"no features\"); fitMode = \"both\"; minFontSize = 6; };\n"
        "  { Text; id = \"badfb\"; text = \"7\"; fontFeatures = bind { \"none\", fallback = tr(\"no features\") }; };\n"
        "  { Text; id = \"badfb1\"; text = \"8\";\n"
        "    fontFeatures = bind { \"none\", mode = \"onetime\", fallback = tr(\"no features\") }; };\n"
        "}\n";
    int start_wrong;
    for (start_wrong = 0; start_wrong < 2; ++start_wrong) {
        LtEnv_ e;
        LnvValue v;
        LNV_REQUIRE(lt_init_(&e));
        lt_set_(&e, "ff", lt_str_(start_wrong == 1 ? "tabular" : "onum"));
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_FLOAT;
        v.u.f = 2.0f;
        lt_set_(&e, "ls", v);
        LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        lt_pump_(&e);
        LNV_CHECK(lt_text_is_(&e, "c", LNV_PROP_FONT_FEATURES, "tnum, ss01=2"));
        LNV_CHECK_NEAR(lnv_node_get_float(e.ui, lt_find_(&e, "c"), LNV_PROP_LETTER_SPACING), 1.5f, 1e-6f);
        LNV_CHECK_NEAR(lnv_node_get_float(e.ui, lt_find_(&e, "c/one"), LNV_PROP_LETTER_SPACING), 2.0f, 1e-6f);
        LNV_CHECK_NEAR(lnv_node_get_float(e.ui, lt_find_(&e, "c/two"), LNV_PROP_LETTER_SPACING), 1.5f, 1e-6f);
        LNV_CHECK(lt_text_is_(&e, "c/key", LNV_PROP_FONT_FEATURES, "tnum"));
        LNV_CHECK(lt_text_is_(&e, "c/badkey", LNV_PROP_FONT_FEATURES, "tnum, ss01=2"));
        LNV_CHECK(lt_text_is_(&e, "c/badfb", LNV_PROP_FONT_FEATURES, "tnum, ss01=2"));
        LNV_CHECK(lt_text_is_(&e, "c/badfb1", LNV_PROP_FONT_FEATURES, "tnum, ss01=2"));
        LNV_CHECK_OK(lnv_node_get(e.ui, lt_find_(&e, "c/badkey"), LNV_PROP_FIT_MODE, &v));
        LNV_CHECK(v.type == LNV_VALUE_ENUM && (uint32_t)v.u.i == LNV_PROP_FIT_MODE_BOTH);
        LNV_CHECK_NEAR(lnv_node_get_float(e.ui, lt_find_(&e, "c/badkey"), LNV_PROP_MIN_FONT_SIZE), 6.0f, 1e-6f);
        if (start_wrong == 1) {
            /* Inherited where the binding has no value; the fallback where there is one. */
            LNV_CHECK_EQ_INT(e.err.count, 5); /* four bindings and "no features" */
            LNV_CHECK(lt_text_is_(&e, "c/one", LNV_PROP_FONT_FEATURES, "tnum, ss01=2"));
            LNV_CHECK(lt_text_is_(&e, "c/two", LNV_PROP_FONT_FEATURES, "tnum, ss01=2"));
            LNV_CHECK(lt_text_is_(&e, "c/once", LNV_PROP_FONT_FEATURES, "liga=0"));
            LNV_CHECK(lt_text_is_(&e, "c/safe", LNV_PROP_FONT_FEATURES, "zero"));
            lt_set_(&e, "ff", lt_str_("onum"));
            lt_pump_(&e);
        } else {
            LNV_CHECK_EQ_INT(e.err.count, 1);
            LNV_CHECK(lt_text_is_(&e, "c/once", LNV_PROP_FONT_FEATURES, "onum"));
        }
        LNV_CHECK(lt_text_is_(&e, "c/one", LNV_PROP_FONT_FEATURES, "onum"));
        LNV_CHECK(lt_text_is_(&e, "c/two", LNV_PROP_FONT_FEATURES, "onum"));
        LNV_CHECK(lt_text_is_(&e, "c/safe", LNV_PROP_FONT_FEATURES, "onum"));

        memset(&e.err, 0, sizeof(e.err));
        lt_set_(&e, "ff", lt_str_("onum=yes"));
        lt_pump_(&e);
        LNV_CHECK_EQ_INT(e.err.count, 3);
        LNV_CHECK_EQ_INT(e.err.error, LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_U64(e.err.prop, LNV_PROP_FONT_FEATURES);
        LNV_CHECK(strstr(e.err.message, "fontFeatures") != NULL);
        LNV_CHECK(lt_text_is_(&e, "c/one", LNV_PROP_FONT_FEATURES, "onum"));
        LNV_CHECK(lt_text_is_(&e, "c/two", LNV_PROP_FONT_FEATURES, "onum"));
        LNV_CHECK(lt_text_is_(&e, "c/safe", LNV_PROP_FONT_FEATURES, "zero"));
        /* The bindings still work, and the next mistake is reported again. */
        lt_set_(&e, "ff", lt_str_("lnum"));
        lt_pump_(&e);
        LNV_CHECK(lt_text_is_(&e, "c/one", LNV_PROP_FONT_FEATURES, "lnum"));
        LNV_CHECK(lt_text_is_(&e, "c/two", LNV_PROP_FONT_FEATURES, "lnum"));
        lt_set_(&e, "ff", lt_str_("lnum,"));
        lt_pump_(&e);
        LNV_CHECK_EQ_INT(e.err.count, 6);
        lt_done_(&e);
    }
}

/* ==== lnv_layout_instance_retranslate ======================================================== */

static void lt_tr_on_(LtEnv_ *e)
{
    e->hooks.resolve_tr = lt_resolve_tr_;
    e->hooks.user = e;
}

typedef struct LtWant_ {
    const char *path;
    const char *text; /* without the "xx:" of the language */
} LtWant_;

static bool lt_all_(const LtEnv_ *e, const LtWant_ *w, size_t count)
{
    bool ok = true;
    size_t i;
    for (i = 0u; i < count; ++i) {
        char want[96];
        const char *p = w[i].text;
        size_t n = 0u;
        for (; *p != '\0' && n + 4u < sizeof(want); ++p) { /* '@' is the language */
            if (*p == '@') {
                want[n++] = e->lang[0];
                want[n++] = e->lang[1];
                want[n++] = ':';
            } else {
                want[n++] = *p;
            }
        }
        want[n] = '\0';
        if (!lt_text_is_(e, w[i].path, LNV_PROP_TEXT, want)) ok = false;
    }
    return ok;
}

typedef struct LtChanges_ {
    int count;
} LtChanges_;

static void lt_changed_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((LtChanges_ *)user)->count++;
}

static const char lt_main_[] =
    "--! lnvl 1\n"
    "{ Column; id = \"c\"; accessibleName = tr(\"root\");\n"
    "  { Text; id = \"hello\"; text = tr(\"hello\"); };\n"
    "  { Button; id = \"btn\"; text = tr(\"save\"); toolTip = tr(\"tip\"); };\n"
    "  { Text; id = \"args\"; text = tr(\"greet\", bind \"n\", \"x\", 3); };\n"
    "  { Text; id = \"plain\"; text = bind \"plain\"; };\n"
    "  { Text; id = \"lit\"; text = \"literal\"; };\n"
    "  { Text; id = \"fb\"; text = bind { \"missing\", fallback = tr(\"none\") }; };\n"
    "  { Text; id = \"nofb\"; text = bind { \"other\", fallback = tr(\"none\") }; };\n"
    "  { Text; id = \"litfb\"; text = bind { \"missing\", fallback = \"-\" }; };\n"
    "  { TextField; id = \"two\"; text = bind { \"other\", mode = \"twoway\", fallback = tr(\"none\") }; };\n"
    "  { Text; id = \"once\"; text = bind { \"missing\", mode = \"onetime\", fallback = tr(\"once\") }; };\n"
    "  { Text; id = \"once2\"; text = bind { \"plain\", mode = \"onetime\", fallback = tr(\"once\") }; };\n"
    "  { Text; id = \"shown\"; text = tr(\"shown\"); when = bind \"show\"; };\n"
    "  { Text; id = \"hidden\"; text = tr(\"hidden\"); when = bind \"not show\"; };\n"
    "  { Repeat; items = bind \"rows\"; key = \"id\";\n"
    "    { Row; { Text; text = tr(\"row\", bind \"item.name\", bind \"index\"); }; { Text; text = tr(\"cell\"); }; };\n"
    "  };\n"
    "}\n";
static const LtWant_ lt_main_texts_[] = {
    {"c/hello", "@hello"},      {"c/btn", "@save"}, {"c/args", "@greet(7,x,3)"}, {"c/plain", "P"},   {"c/lit", "literal"},
    {"c/fb", "@none"},          {"c/nofb", "O"},    {"c/litfb", "-"},            {"c/two", "O"},     {"c/once", "@once"},
    {"c/once2", "P"},           {"c/shown", "@shown"},
};
#define LT_MAIN_TEXTS_ (sizeof(lt_main_texts_) / sizeof(lt_main_texts_[0]))
/* accessibleName, hello, save, tip, args, fb, once, shown, two rows of two; "nofb" has a value. */
#define LT_MAIN_CALLS_ 12

static void lt_main_model_(LtEnv_ *e)
{
    LnvValue t;
    memset(&t, 0, sizeof(t));
    t.type = LNV_VALUE_BOOL;
    t.u.b = true;
    lt_set_(e, "plain", lt_str_("P"));
    lt_set_(e, "other", lt_str_("O"));
    lt_set_(e, "n", lt_int_(7));
    lt_set_(e, "show", t);
    lt_set_(e, "rows.count", lt_int_(2));
    lt_set_(e, "rows[0].id", lt_str_("a"));
    lt_set_(e, "rows[0].name", lt_str_("A"));
    lt_set_(e, "rows[1].id", lt_str_("b"));
    lt_set_(e, "rows[1].name", lt_str_("B"));
}

static bool lt_row_is_(const LtEnv_ *e, uint32_t index, const char *first, const char *second)
{
    LnvNode row = lnv_node_first_child(e->ui, lt_find_(e, "c")), a, b;
    const char *sa, *sb;
    /* The rows come after everything that has a name. */
    while (row.id != 0u && lnv_node_widget(e->ui, row) != LNV_WIDGET_ROW) row = lnv_node_next_sibling(e->ui, row);
    while (index-- > 0u) row = lnv_node_next_sibling(e->ui, row);
    a = lnv_node_first_child(e->ui, row);
    b = lnv_node_next_sibling(e->ui, a);
    sa = lnv_node_get_string(e->ui, a, LNV_PROP_TEXT, NULL);
    sb = lnv_node_get_string(e->ui, b, LNV_PROP_TEXT, NULL);
    if (sa != NULL && sb != NULL && strcmp(sa, first) == 0 && strcmp(sb, second) == 0) return true;
    printf("  row: \"%s\" \"%s\"\n", sa != NULL ? sa : "(null)", sb != NULL ? sb : "(null)");
    return false;
}

/* Fixed keys, arguments, fallbacks, when and Repeat; and nothing else. */
static void test_lt_retranslate(void)
{
    int binary;
    for (binary = 0; binary < 2; ++binary) {
        LtEnv_ e;
        LnvNode before[LT_MAIN_TEXTS_];
        LtChanges_ others;
        LnvSubscription sub;
        size_t i;
        LNV_REQUIRE(lt_init_(&e));
        lt_tr_on_(&e);
        lt_main_model_(&e);
        LNV_REQUIRE((binary == 1 ? lt_load_binary_(&e, lt_main_) : lt_load_(&e, lt_main_)) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        lt_pump_(&e);
        LNV_CHECK(lt_all_(&e, lt_main_texts_, LT_MAIN_TEXTS_));
        LNV_CHECK(lt_row_is_(&e, 1u, "en:row(B,1)", "en:cell"));
        for (i = 0u; i < LT_MAIN_TEXTS_; ++i) before[i] = lt_find_(&e, lt_main_texts_[i].path);
        memset(&others, 0, sizeof(others));
        for (i = 0u; i < LT_MAIN_TEXTS_; ++i) {
            if (strchr(lt_main_texts_[i].text, '@') != NULL) continue;
            LNV_CHECK_OK(lnv_node_on(e.ui, before[i], LNV_UI_EVENT_PROPERTY_CHANGED, 0u, lt_changed_, &others, &sub));
        }

        e.lang = "de";
        e.tr_calls = 0;
        e.model.gets = 0;
        e.model.gets_plain = 0;
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        LNV_CHECK_EQ_INT(e.tr_calls, LT_MAIN_CALLS_);
        LNV_CHECK_EQ_INT(e.model.gets_plain, 0);
        LNV_CHECK_EQ_INT(e.model.gets, 5); /* n, missing and other for the fallbacks, two names */
        LNV_CHECK(lt_all_(&e, lt_main_texts_, LT_MAIN_TEXTS_)); /* at once, not in the next frame */
        lt_pump_(&e);
        LNV_CHECK(lt_all_(&e, lt_main_texts_, LT_MAIN_TEXTS_));
        LNV_CHECK(lt_text_is_(&e, "c", LNV_PROP_ACCESSIBLE_NAME, "de:root"));
        LNV_CHECK(lt_text_is_(&e, "c/btn", LNV_PROP_TOOL_TIP, "de:tip"));
        LNV_CHECK(lt_row_is_(&e, 0u, "de:row(A,0)", "de:cell"));
        LNV_CHECK(lt_row_is_(&e, 1u, "de:row(B,1)", "de:cell"));
        for (i = 0u; i < LT_MAIN_TEXTS_; ++i) LNV_CHECK_EQ_U64(lt_find_(&e, lt_main_texts_[i].path).id, before[i].id);
        LNV_CHECK_EQ_INT(others.count, 0);
        LNV_CHECK_EQ_INT(e.err.count, 0);

        /* The bindings still follow the model, in the new language, and what is made from now on has it too. */
        {
            LnvValue t;
            memset(&t, 0, sizeof(t));
            t.type = LNV_VALUE_BOOL;
            lt_set_(&e, "show", t);
        }
        lt_set_(&e, "n", lt_int_(8));
        lt_set_(&e, "rows[2].id", lt_str_("c"));
        lt_set_(&e, "rows[2].name", lt_str_("C"));
        lt_set_(&e, "rows.count", lt_int_(3));
        lt_pump_(&e);
        LNV_CHECK(lt_text_is_(&e, "c/args", LNV_PROP_TEXT, "de:greet(8,x,3)"));
        LNV_CHECK(lt_text_is_(&e, "c/hidden", LNV_PROP_TEXT, "de:hidden"));
        LNV_CHECK(lt_row_is_(&e, 2u, "de:row(C,2)", "de:cell"));
        lt_set_(&e, "missing", lt_str_("M"));
        lt_pump_(&e);
        e.lang = "fr";
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        LNV_CHECK(lt_text_is_(&e, "c/fb", LNV_PROP_TEXT, "M"));
        LNV_CHECK(lt_text_is_(&e, "c/once", LNV_PROP_TEXT, "fr:once")); /* once is once */
        LNV_CHECK(lt_row_is_(&e, 2u, "fr:row(C,2)", "fr:cell"));

        /* Another model afterwards, and hot reload: everything is where it was. */
        LNV_CHECK_OK(lnv_layout_apply_patch(e.inst, e.doc, NULL));
        e.lang = "it";
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        LNV_CHECK(lt_text_is_(&e, "c/hello", LNV_PROP_TEXT, "it:hello"));
        LNV_CHECK_OK(lnv_layout_instance_set_model(e.inst, NULL));
        e.lang = "es";
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        lt_pump_(&e);
        LNV_CHECK(lt_text_is_(&e, "c/fb", LNV_PROP_TEXT, "es:none"));
        LNV_CHECK(lt_text_is_(&e, "c/hello", LNV_PROP_TEXT, "es:hello"));
        lt_done_(&e);
    }
}

/* tr() as a parameter: it reaches properties, expressions, arguments and conditions, also through another component. */
static void test_lt_retranslate_components(void)
{
    static const char src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\"; uses = { \"res://lib.lnvl\" };\n"
        "  { Outer; id = \"o\"; title = tr(\"title\"); };\n"
        "  { Wrap; id = \"w\"; title = tr(\"title\"); };\n"
        "  { Inner; id = \"l\"; label = \"L\"; extra = \"E\"; { Text; id = \"slot\"; text = tr(\"slot\"); }; };\n"
        "}\n";
    static const LtWant_ want[] = {
        {"c/o/p", "@title"}, {"c/o/expr", "<@title>"}, {"c/o/extra", "@extra"}, {"c/o/tr", "@in(@title)"},
        {"c/o/trb", "@inb(@title)"}, {"c/o/fixed", "FP"}, {"c/o/once", "@title"},
        {"c/w/own", "@title"}, {"c/w/in/p", "@title"}, {"c/w/in/expr", "<@title>"}, {"c/w/in/extra", "G"},
        {"c/w/in/tr", "@in(@title)"},
        {"c/l/p", "L"}, {"c/l/expr", "<L>"}, {"c/l/extra", "E"}, {"c/l/tr", "@in(L)"}, {"c/l/slot", "@slot"},
    };
    int binary, round;
    for (binary = 0; binary < 2; ++binary) {
        LtEnv_ e;
        LNV_REQUIRE(lt_init_(&e));
        lt_tr_on_(&e);
        lt_set_(&e, "plain", lt_str_("P"));
        LNV_REQUIRE((binary == 1 ? lt_load_binary_(&e, src) : lt_load_(&e, src)) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        lt_pump_(&e);
        LNV_CHECK(lt_all_(&e, want, sizeof(want) / sizeof(want[0])));
        LNV_CHECK(lnv_node_is_null(lt_find_(&e, "c/o/german")));
        for (round = 0; round < 4; ++round) {
            e.lang = round % 2 == 0 ? "de" : "en";
            e.tr_calls = 0;
            e.model.gets_plain = 0;
            LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
            LNV_CHECK(lt_all_(&e, want, sizeof(want) / sizeof(want[0])));
            /* o: title, extra, in, inb; w: title, in, inb; l: in, inb, slot. "w" when it has just been made. */
            LNV_CHECK_EQ_INT(e.tr_calls, round % 2 == 0 ? 11 : 10);
            LNV_CHECK_EQ_INT(e.model.gets_plain, 0); /* "fixed" reads other parameters */
            LNV_CHECK_EQ_INT((int)lnv_node_is_null(lt_find_(&e, "c/o/german")), round % 2);
            if (round % 2 == 0) LNV_CHECK(lt_text_is_(&e, "c/o/german", LNV_PROP_TEXT, "de:w"));
            lt_pump_(&e);
            LNV_CHECK(lt_all_(&e, want, sizeof(want) / sizeof(want[0])));
        }
        LNV_CHECK_EQ_INT(e.err.count, 0);
        lt_done_(&e);
    }
}

static void lt_type_(LtEnv_ *e, LnvEventType type, const char *text)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    e->t += 1000000LL;
    ev.timestamp_ns = e->t;
    ev.type = type;
    if (type == LNV_EVENT_TEXT_INPUT) {
        ev.u.text.text = text;
    } else {
        ev.u.editing.text = text;
        ev.u.editing.cursor = 1;
    }
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    lt_pump_(e);
}

/* What the user is in the middle of is still there. */
static void test_lt_retranslate_keeps_user_state(void)
{
    static const char src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\";\n"
        "  { TextField; id = \"f1\"; text = tr(\"name\"); placeholder = tr(\"hint\"); };\n"
        "  { TextField; id = \"f2\"; text = tr(\"name\", bind \"n\"); };\n"
        "  { TextField; id = \"f3\"; text = bind { \"missing\", fallback = tr(\"name\") }; };\n"
        "  { TextArea; id = \"a1\"; text = tr(\"note\"); };\n"
        "  { TextArea; id = \"a2\"; text = tr(\"note\", bind \"n\"); };\n"
        "  { ComboBox; id = \"b1\"; editable = true; text = tr(\"name\"); };\n"
        "  { ComboBox; id = \"b2\"; editable = true; text = tr(\"name\", bind \"n\"); };\n"
        "  { TextField; id = \"clean\"; text = tr(\"name\"); };\n"
        "  { ComboBox; id = \"clean2\"; editable = true; text = tr(\"name\", bind \"n\"); };\n"
        "  { ScrollView; id = \"s\"; height = 40;\n"
        "    { Column; { Text; id = \"t\"; text = tr(\"tall\"); height = 400; }; }; };\n"
        "}\n";
    static const char *const typed[] = {"c/f1", "c/f2", "c/f3", "c/a1", "c/a2", "c/b1", "c/b2"};
    size_t i;
    for (i = 0u; i < sizeof(typed) / sizeof(typed[0]); ++i) {
        int composing;
        for (composing = 0; composing < 2; ++composing) {
            LtEnv_ e;
            LnvNode n;
            LnvSemanticInfo si = lnv_semantic_info_init(), after = lnv_semantic_info_init();
            LnvValue off;
            LnvNode focused;
            char text[64];
            LNV_REQUIRE(lt_init_(&e));
            lt_tr_on_(&e);
            lt_set_(&e, "n", lt_int_(1));
            LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
            LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
            lt_pump_(&e);
            memset(&off, 0, sizeof(off));
            off.type = LNV_VALUE_POINT;
            off.u.vec2 = lnv_vec2(0.0f, 60.0f);
            LNV_CHECK_OK(lnv_node_set(e.ui, lt_find_(&e, "c/s"), LNV_PROP_SCROLL_OFFSET, &off));
            n = lt_find_(&e, typed[i]);
            focused = lnv_node_widget(e.ui, n) == LNV_WIDGET_COMBO_BOX ? lnv_node_first_child(e.ui, n) : n; /* its field */
            LNV_CHECK_OK(lnv_node_focus(e.ui, focused, LNV_FOCUS_PROGRAM));
            lt_pump_(&e);
            lt_type_(&e, composing == 1 ? LNV_EVENT_TEXT_EDITING : LNV_EVENT_TEXT_INPUT, "zz");
            (void)snprintf(text, sizeof(text), "%s", lnv_node_get_string(e.ui, n, LNV_PROP_TEXT, NULL));
            /* A ComboBox takes the text of its field over later. */
            LNV_CHECK_EQ_INT((int)(strstr(lnv_node_get_string(e.ui, focused, LNV_PROP_TEXT, NULL), "zz") != NULL), 1 - composing);
            LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(n), &si));
            e.lang = "de";
            LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
            lt_pump_(&e);
            LNV_CHECK(lt_text_is_(&e, typed[i], LNV_PROP_TEXT, text));
            LNV_CHECK_EQ_INT((int)(strstr(lnv_node_get_string(e.ui, focused, LNV_PROP_TEXT, NULL), "zz") != NULL), 1 - composing);
            LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(n), &after));
            LNV_CHECK_EQ_U64(after.text_sel_start, si.text_sel_start);
            LNV_CHECK_EQ_U64(after.text_sel_end, si.text_sel_end);
            LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, focused.id);
            LNV_CHECK_OK(lnv_node_get(e.ui, lt_find_(&e, "c/s"), LNV_PROP_SCROLL_OFFSET, &off));
            LNV_CHECK_NEAR(off.u.vec2.y, 60.0f, 0.01f);
            LNV_CHECK(lt_text_is_(&e, "c/clean", LNV_PROP_TEXT, "de:name"));
            LNV_CHECK(lt_text_is_(&e, "c/clean2", LNV_PROP_TEXT, "de:name(1)"));
            LNV_CHECK(lt_text_is_(&e, "c/s/t", LNV_PROP_TEXT, "de:tall"));
            LNV_CHECK(lt_text_is_(&e, "c/f1", LNV_PROP_PLACEHOLDER, "de:hint"));
            if (composing == 1) {
                /* The composition ends in the text that was there. */
                lt_type_(&e, LNV_EVENT_TEXT_INPUT, "yy");
                LNV_CHECK(strstr(lnv_node_get_string(e.ui, focused, LNV_PROP_TEXT, NULL), "yy") != NULL);
                if (strcmp(typed[i], "c/b2") != 0) { /* KI-394: the field of a ComboBox does not show a bound text at first */
                    LNV_CHECK(strstr(lnv_node_get_string(e.ui, focused, LNV_PROP_TEXT, NULL), "en:") != NULL);
                }
            }
            lt_done_(&e);
        }
    }
}

/* What the application has changed itself is treated as lnv_layout_instance_set_model does it: a property with a binding
 * gets the value of the binding, one without keeps what it has. */
static void test_lt_retranslate_keeps_changed_properties(void)
{
    LtEnv_ e;
    int by_model;
    for (by_model = 0; by_model < 2; ++by_model) {
        LNV_REQUIRE(lt_init_(&e));
        lt_tr_on_(&e);
        lt_main_model_(&e);
        LNV_REQUIRE(lt_load_(&e, lt_main_) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        lt_pump_(&e);
        LNV_CHECK_OK(lnv_node_set_string(e.ui, lt_find_(&e, "c/hello"), LNV_PROP_TEXT, "mine"));
        LNV_CHECK_OK(lnv_node_set_string(e.ui, lt_find_(&e, "c/args"), LNV_PROP_TEXT, "mine"));
        LNV_CHECK_OK(lnv_node_set_string(e.ui, lt_find_(&e, "c/once"), LNV_PROP_TEXT, "mine"));
        LNV_CHECK_OK(lnv_node_clear(e.ui, lt_find_(&e, "c/btn"), LNV_PROP_TOOL_TIP));
        e.lang = "de";
        if (by_model == 1) LNV_CHECK_OK(lnv_layout_instance_set_model(e.inst, &e.model.base));
        else LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        lt_pump_(&e);
        LNV_CHECK(lt_text_is_(&e, "c/hello", LNV_PROP_TEXT, "mine"));
        LNV_CHECK(lt_text_is_(&e, "c/once", LNV_PROP_TEXT, "mine"));
        LNV_CHECK(lt_text_is_(&e, "c/args", LNV_PROP_TEXT, "de:greet(7,x,3)"));
        LNV_CHECK(lt_text_is_(&e, "c/btn", LNV_PROP_TOOL_TIP, ""));
        lt_done_(&e);
    }
    /* Without a model a two-way binding has set its fallback, once. */
    LNV_REQUIRE(lt_init_(&e));
    lt_tr_on_(&e);
    LNV_REQUIRE(lt_load_(&e, lt_main_) == LNV_OK);
    LNV_REQUIRE(lt_make_(&e, false) == LNV_OK);
    lt_pump_(&e);
    LNV_CHECK(lt_text_is_(&e, "c/two", LNV_PROP_TEXT, "en:none"));
    e.lang = "de";
    LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
    LNV_CHECK(lt_text_is_(&e, "c/two", LNV_PROP_TEXT, "de:none"));
    LNV_CHECK_OK(lnv_node_set_string(e.ui, lt_find_(&e, "c/two"), LNV_PROP_TEXT, "typed"));
    e.lang = "fr";
    LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
    LNV_CHECK(lt_text_is_(&e, "c/two", LNV_PROP_TEXT, "typed"));
    lt_done_(&e);
}

/* What goes wrong stays as it is and is reported, and the rest goes on. */
static void test_lt_retranslate_failures(void)
{
    static const struct { const char *key; const char *path; LnvPropId prop; const char *old; } c[] = {
        {"hello", "c/hello", LNV_PROP_TEXT, "en:hello"},   {"tip", "c/btn", LNV_PROP_TOOL_TIP, "en:tip"},
        {"greet", "c/args", LNV_PROP_TEXT, "en:greet(7,x,3)"}, {"none", "c/fb", LNV_PROP_TEXT, "en:none"},
        {"once", "c/once", LNV_PROP_TEXT, "en:once"},      {"shown", "c/shown", LNV_PROP_TEXT, "en:shown"},
    };
    size_t i;
    int k;
    for (i = 0u; i < sizeof(c) / sizeof(c[0]); ++i) {
        for (k = 0; k < 4; ++k) {
            static const LnvResult results[4] = {LNV_ERR_IO, LNV_ERR_OUT_OF_MEMORY, LNV_OK, LNV_ERR_NOT_FOUND};
            LtEnv_ e;
            LNV_REQUIRE(lt_init_(&e));
            lt_tr_on_(&e);
            lt_main_model_(&e);
            LNV_REQUIRE(lt_load_(&e, lt_main_) == LNV_OK);
            LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
            lt_pump_(&e);
            e.lang = "de";
            e.bad_key = c[i].key;
            e.bad_result = results[k]; /* LNV_OK: with a zero byte in the text */
            LNV_CHECK_EQ_INT(lnv_layout_instance_retranslate(e.inst), k == 1 ? LNV_ERR_OUT_OF_MEMORY : LNV_OK);
            lt_pump_(&e);
            if (k == 3) {
                LNV_CHECK_EQ_INT(e.err.count, 0);
                LNV_CHECK(lt_text_is_(&e, c[i].path, c[i].prop, c[i].key)); /* no such text: the key */
            } else {
                LNV_CHECK_EQ_INT(e.err.count, 1);
                LNV_CHECK_EQ_INT(e.err.error, k == 2 ? LNV_ERR_INVALID_DATA : results[k]);
                LNV_CHECK_EQ_U64(e.err.prop, c[i].prop);
                LNV_CHECK(lt_text_is_(&e, c[i].path, c[i].prop, c[i].old));
            }
            LNV_CHECK(lt_text_is_(&e, "c", LNV_PROP_ACCESSIBLE_NAME, "de:root"));
            LNV_CHECK(lt_row_is_(&e, 1u, "de:row(B,1)", "de:cell"));
            /* The same mistake is reported in the next language too, and repaired when it is gone. */
            if (k != 3) {
                LNV_CHECK_EQ_INT(lnv_layout_instance_retranslate(e.inst), k == 1 ? LNV_ERR_OUT_OF_MEMORY : LNV_OK);
                LNV_CHECK_EQ_INT(e.err.count, 2);
            }
            e.bad_key = NULL;
            LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
            LNV_CHECK(lt_all_(&e, lt_main_texts_, LT_MAIN_TEXTS_));
            lt_done_(&e);
        }
    }
    {
        /* A parameter that fails keeps its text everywhere; without the hook the keys are the text. */
        static const char src[] = "--! lnvl 1\n{ Column; id = \"c\"; uses = { \"res://lib.lnvl\" };\n"
                                  "  { Outer; id = \"o\"; title = tr(\"title\"); }; }\n";
        LtEnv_ e;
        LNV_REQUIRE(lt_init_(&e));
        lt_tr_on_(&e);
        LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        e.lang = "de";
        e.bad_key = "title";
        e.bad_result = LNV_ERR_IO;
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        LNV_CHECK_EQ_INT(e.err.count, 1);
        LNV_CHECK(lt_text_is_(&e, "c/o/p", LNV_PROP_TEXT, "en:title"));
        LNV_CHECK(lt_text_is_(&e, "c/o/expr", LNV_PROP_TEXT, "<en:title>"));
        LNV_CHECK(lt_text_is_(&e, "c/o/extra", LNV_PROP_TEXT, "de:extra"));
        LNV_CHECK(lt_text_is_(&e, "c/o/tr", LNV_PROP_TEXT, "de:in(en:title)"));
        lt_done_(&e);

        LNV_REQUIRE(lt_init_(&e));
        LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        LNV_CHECK(lt_text_is_(&e, "c/o/p", LNV_PROP_TEXT, "title"));
        lt_done_(&e);
    }
}

/* Every allocation once: the call says so, nothing is half done, and the next call finishes it. */
static void test_lt_retranslate_out_of_memory(void)
{
    static const char src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\"; uses = { \"res://lib.lnvl\" };\n"
        "  { Text; id = \"hello\"; text = tr(\"hello\"); };\n"
        "  { Text; id = \"args\"; text = tr(\"greet\", bind \"plain\"); };\n"
        "  { Text; id = \"fb\"; text = bind { \"missing\", fallback = tr(\"none\") }; };\n"
        "  { Wrap; id = \"w\"; title = tr(\"title\"); };\n"
        "  { Outer; id = \"o\"; title = tr(\"title\"); };\n"
        "}\n";
    static const LtWant_ want[] = {
        {"c/hello", "@hello"}, {"c/args", "@greet(P)"}, {"c/fb", "@none"}, {"c/w/own", "@title"}, {"c/w/in/p", "@title"},
        {"c/w/in/expr", "<@title>"}, {"c/w/in/tr", "@in(@title)"}, {"c/o/p", "@title"}, {"c/o/extra", "@extra"},
        {"c/o/once", "@title"}, {"c/o/trb", "@inb(@title)"},
    };
    const char *langs[2] = {NULL, "de"};
    char other[3] = "aa"; /* always a new language, whose texts are nowhere yet */
    LtEnv_ e;
    int to;
    LNV_REQUIRE(lt_init_(&e));
    lt_tr_on_(&e);
    lt_set_(&e, "plain", lt_str_("P"));
    LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
    LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
    lt_pump_(&e);
    for (to = 0; to < 2; ++to) { /* German has a node more */
        int64_t at;
        int failed = 0;
        bool done = false;
        for (at = 0; at < 1000 && !done; ++at) {
            LnvAllocStats st0, st1;
            LnvResult r;
            other[0] = (char)('a' + (at / 26) % 26);
            other[1] = (char)(to == 0 ? 'a' + at % 26 : 'A' + at % 26);
            langs[0] = other;
            e.lang = langs[1 - to];
            LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
            e.lang = langs[to];
            lnv_tracking_allocator_stats(&e.tr, &st0);
            lnv_tracking_allocator_fail_after(&e.tr, at);
            r = lnv_layout_instance_retranslate(e.inst);
            lnv_tracking_allocator_fail_after(&e.tr, -1);
            lnv_tracking_allocator_stats(&e.tr, &st1);
            done = st0.failed_count == st1.failed_count;
            if (r != (done ? LNV_OK : LNV_ERR_OUT_OF_MEMORY)) {
                lnv_test_failf(__FILE__, __LINE__, "to %s, allocation %d: %d", e.lang, (int)at, (int)r);
            }
            if (!done) failed++;
            lt_pump_(&e);
            LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
            if (!lt_all_(&e, want, sizeof(want) / sizeof(want[0]))) {
                lnv_test_failf(__FILE__, __LINE__, "to %s, allocation %d", e.lang, (int)at);
            }
            LNV_CHECK_EQ_INT((int)lnv_node_is_null(lt_find_(&e, "c/o/german")), 1 - to);
        }
        if (!done || failed < 10) {
            lnv_test_failf(__FILE__, __LINE__, "to %s: %d failures, the end %d", e.lang, failed, (int)done);
        }
    }
    lt_done_(&e);
}

/* A hot reload sets every translated text again, also one that the application has changed. From then on it is the text of
 * the layout again, in any language. */
static void test_lt_retranslate_after_patch(void)
{
    LtEnv_ e;
    LnvLayoutDoc *first;
    LNV_REQUIRE(lt_init_(&e));
    lt_tr_on_(&e);
    lt_main_model_(&e);
    LNV_REQUIRE(lt_load_(&e, lt_main_) == LNV_OK);
    first = e.doc;
    LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
    lt_pump_(&e);
    LNV_CHECK_OK(lnv_node_set_string(e.ui, lt_find_(&e, "c/btn"), LNV_PROP_TEXT, "mine"));
    LNV_REQUIRE(lt_load_(&e, lt_main_) == LNV_OK);
    LNV_CHECK_OK(lnv_layout_apply_patch(e.inst, e.doc, NULL));
    lnv_layout_doc_release(first);
    lt_pump_(&e);
    LNV_CHECK(lt_text_is_(&e, "c/btn", LNV_PROP_TEXT, "en:save"));
    e.lang = "de";
    LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
    LNV_CHECK(lt_text_is_(&e, "c/hello", LNV_PROP_TEXT, "de:hello"));
    LNV_CHECK(lt_text_is_(&e, "c", LNV_PROP_ACCESSIBLE_NAME, "de:root"));
    LNV_CHECK(lt_text_is_(&e, "c/args", LNV_PROP_TEXT, "de:greet(7,x,3)"));
    LNV_CHECK(lt_text_is_(&e, "c/once", LNV_PROP_TEXT, "de:once"));
    LNV_CHECK(lt_text_is_(&e, "c/btn", LNV_PROP_TEXT, "de:save"));
    lt_done_(&e);
}

/* A change of the model that is waiting for the next frame is taken along, and not evaluated a second time there. */
static void test_lt_retranslate_with_changes_waiting(void)
{
    LtEnv_ e;
    LNV_REQUIRE(lt_init_(&e));
    lt_tr_on_(&e);
    lt_main_model_(&e);
    LNV_REQUIRE(lt_load_(&e, lt_main_) == LNV_OK);
    LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
    lt_pump_(&e);
    e.lang = "de";
    e.tr_calls = 0;
    lt_set_(&e, "n", lt_int_(8));
    LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
    LNV_CHECK(lt_text_is_(&e, "c/args", LNV_PROP_TEXT, "de:greet(8,x,3)"));
    LNV_CHECK_EQ_INT(e.tr_calls, LT_MAIN_CALLS_);
    lt_pump_(&e);
    LNV_CHECK_EQ_INT(e.tr_calls, LT_MAIN_CALLS_);
    lt_done_(&e);
}

static LtEnv_ *lt_probe_env_; /* what the widget below works on */

static LnvMeasureResult lt_probe_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvMeasureResult m;
    LNV_UNUSED(self);
    LNV_UNUSED(constraints);
    memset(&m, 0, sizeof(m));
    if (lt_probe_env_ != NULL && lt_probe_env_->inst != NULL) {
        lt_probe_env_->seen = lnv_layout_instance_retranslate(lt_probe_env_->inst);
    }
    return m;
}

/* Nothing may change during layout: not even resolve_tr is called. */
static void test_lt_retranslate_during_layout(void)
{
    LtEnv_ e;
    LnvWidgetClassDesc cd;
    LnvWidgetCallbacks cb;
    LnvWidgetClassId id = 0;
    LnvNode probe = {0u};
    memset(&cd, 0, sizeof(cd));
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.measure = lt_probe_measure_;
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "LtProbe";
    cd.callbacks = &cb;
    LNV_REQUIRE(lt_init_(&e));
    lt_tr_on_(&e);
    lt_main_model_(&e);
    LNV_REQUIRE(lt_load_(&e, lt_main_) == LNV_OK);
    LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
    lt_pump_(&e);
    LNV_CHECK_OK(lnv_ui_register_widget(e.ui, &cd, &id));
    LNV_CHECK_OK(lnv_node_create(e.ui, id, &probe));
    LNV_CHECK_OK(lnv_node_append(e.ui, lt_find_(&e, "c"), probe));
    e.lang = "de";
    e.tr_calls = 0;
    e.seen = LNV_OK;
    lt_probe_env_ = &e;
    lt_pump_(&e);
    lt_probe_env_ = NULL;
    LNV_CHECK_EQ_INT(e.seen, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(e.tr_calls, 0);
    LNV_CHECK(lt_text_is_(&e, "c/hello", LNV_PROP_TEXT, "en:hello"));
    lt_done_(&e);
}

/* A condition that there was no memory for is not a false one: what it shows stays. */
static void test_lt_retranslate_condition_out_of_memory(void)
{
    static const char src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\"; uses = { \"res://lib.lnvl\" }; { Shown; id = \"s\"; label = tr(\"title\"); }; }\n";
    char lang[400]; /* the condition needs more room than ever before */
    int64_t at;
    int failed = 0;
    bool done = false;
    memset(lang, 'x', sizeof(lang) - 1u);
    lang[sizeof(lang) - 1u] = '\0';
    for (at = 0; at < 100 && !done; ++at) {
        LtEnv_ e;
        LnvNode shown;
        LnvAllocStats st;
        uint64_t before;
        LnvResult r;
        LNV_REQUIRE(lt_init_(&e));
        lt_tr_on_(&e);
        LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        lt_pump_(&e);
        shown = lt_find_(&e, "c/s/text");
        LNV_CHECK(!lnv_node_is_null(shown));
        e.lang = lang;
        lnv_tracking_allocator_stats(&e.tr, &st);
        before = st.failed_count;
        lnv_tracking_allocator_fail_after(&e.tr, at);
        r = lnv_layout_instance_retranslate(e.inst);
        lnv_tracking_allocator_fail_after(&e.tr, -1);
        lnv_tracking_allocator_stats(&e.tr, &st);
        done = st.failed_count == before;
        LNV_CHECK_EQ_INT((int)r, (int)(done ? LNV_OK : LNV_ERR_OUT_OF_MEMORY));
        if (!done) failed++;
        LNV_CHECK_EQ_U64(lt_find_(&e, "c/s/text").id, shown.id);
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        LNV_CHECK_EQ_U64(lt_find_(&e, "c/s/text").id, shown.id);
        lt_done_(&e);
    }
    LNV_CHECK(done && failed >= 3);
}

/* Each language takes the place of the one before it. */
static void test_lt_retranslate_does_not_grow(void)
{
    LtEnv_ e;
    char lang[3] = "aa";
    uint64_t live = 0u;
    int i;
    LNV_REQUIRE(lt_init_(&e));
    lt_tr_on_(&e);
    lt_main_model_(&e);
    LNV_REQUIRE(lt_load_(&e, lt_main_) == LNV_OK);
    LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
    e.lang = lang;
    for (i = 0; i < 60; ++i) {
        LnvAllocStats st;
        lang[0] = (char)('a' + i / 26);
        lang[1] = (char)('a' + i % 26);
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        lt_pump_(&e);
        lt_pump_(&e);
        lnv_tracking_allocator_stats(&e.tr, &st);
        if (i == 20) live = st.live_count;
        if (i > 20 && st.live_count != live) {
            lnv_test_failf(__FILE__, __LINE__, "language %d: %d blocks, %d before", i, (int)st.live_count, (int)live);
        }
    }
    lt_done_(&e);
}

static void lt_call_again_(LtEnv_ *e) { if (e->inst != NULL) e->seen = lnv_layout_instance_retranslate(e->inst); }
static void lt_destroy_in_callback_(LtEnv_ *e) { lnv_layout_instance_destroy(e->inst); }
static void lt_change_model_(LtEnv_ *e) { lt_set_(e, "rows.count", lt_int_(e->tr_calls % 3)); }
static void lt_handler_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LtEnv_ *e = (LtEnv_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    e->lang = "de";
    e->seen = lnv_layout_instance_retranslate(e->inst);
}

/* From callbacks: not from those of the instance itself, but a click on the button for the language is fine. */
static void test_lt_retranslate_reentry(void)
{
    LtEnv_ e;
    int k;
    LNV_CHECK_EQ_INT(lnv_layout_instance_retranslate(NULL), LNV_ERR_INVALID_ARGUMENT);
    for (k = 0; k < 4; ++k) {
        LNV_REQUIRE(lt_init_(&e));
        lt_tr_on_(&e);
        lt_main_model_(&e);
        LNV_REQUIRE(lt_load_(&e, lt_main_) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        lt_pump_(&e);
        e.lang = "de";
        e.seen = LNV_OK;
        e.tr_calls = 0;
        if (k == 0) {
            e.in_callback = lt_call_again_;
            LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
            LNV_CHECK_EQ_INT(e.seen, LNV_ERR_PRECONDITION);
            LNV_CHECK_EQ_INT(e.tr_calls, LT_MAIN_CALLS_);
            LNV_CHECK(lt_all_(&e, lt_main_texts_, LT_MAIN_TEXTS_));
        } else if (k == 1) {
            e.in_callback = lt_destroy_in_callback_;
            LNV_CHECK_EQ_INT(lnv_layout_instance_retranslate(e.inst), LNV_ERR_PRECONDITION);
            LNV_CHECK_EQ_INT(e.tr_calls, 1);
            e.inst = NULL;
            LNV_CHECK(lnv_node_is_null(lt_find_(&e, "c")));
        } else if (k == 2) {
            e.in_callback = lt_change_model_; /* rows come and go while it is under way */
            LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
            e.in_callback = NULL;
            lt_pump_(&e);
            LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
            LNV_CHECK(lt_all_(&e, lt_main_texts_, LT_MAIN_TEXTS_));
        } else {
            LnvSubscription sub;
            LNV_CHECK_OK(lnv_node_on(e.ui, lt_find_(&e, "c/btn"), LNV_UI_EVENT_CLICK, 0u, lt_handler_, &e, &sub));
            LNV_CHECK_OK(lnv_ui_dispatch(e.ui, lt_find_(&e, "c/btn"), LNV_UI_EVENT_CLICK, NULL));
            LNV_CHECK_EQ_INT(e.seen, LNV_OK);
            LNV_CHECK(lt_all_(&e, lt_main_texts_, LT_MAIN_TEXTS_));
        }
        e.in_callback = NULL;
        lt_pump_(&e);
        lt_done_(&e);
    }
}

LNV_TEST_SUITE(layout_text) = {
    {"layout.runtime.font_features_from_binding", test_lt_font_features_from_binding},
    {"layout.runtime.retranslate", test_lt_retranslate},
    {"layout.runtime.retranslate_components", test_lt_retranslate_components},
    {"layout.runtime.retranslate_keeps_user_state", test_lt_retranslate_keeps_user_state},
    {"layout.runtime.retranslate_keeps_changed_properties", test_lt_retranslate_keeps_changed_properties},
    {"layout.runtime.retranslate_failures", test_lt_retranslate_failures},
    {"layout.runtime.retranslate_out_of_memory", test_lt_retranslate_out_of_memory},
    {"layout.runtime.retranslate_after_patch", test_lt_retranslate_after_patch},
    {"layout.runtime.retranslate_with_changes_waiting", test_lt_retranslate_with_changes_waiting},
    {"layout.runtime.retranslate_during_layout", test_lt_retranslate_during_layout},
    {"layout.runtime.retranslate_condition_out_of_memory", test_lt_retranslate_condition_out_of_memory},
    {"layout.runtime.retranslate_does_not_grow", test_lt_retranslate_does_not_grow},
    {"layout.runtime.retranslate_reentry", test_lt_retranslate_reentry},
};
LNV_TEST_SUITE_COUNT(layout_text);
