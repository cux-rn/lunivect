/*
 * What RFC-0038 adds to layouts: fontFeatures from a binding, and lnv_layout_instance_retranslate (T5-OPUS-N).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "test_font_features_cases.h"
#include "lunivect/layout.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_pickers.h"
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
    const char *no_memory_for; /* a path */
    struct LtEnv_ *arm;     /* lt_fail_ from the next question on: lnv_store_set needs memory itself */
    bool arm_once;
    int64_t arm_at;
} LtModel_;

typedef struct LtEnv_ {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvStore *store;
    LnvUi *ui;
    LnvLayoutDoc *doc;
    LnvLayoutInstance *inst;
    LnvLayoutInstance **goes; /* lt_one_goes_ destroys it */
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

/* Below the tracking allocator: request `lt_once_at_` fails, and all after it have memory again. lnv_tracking_allocator_fail_after
 * fails them all, which hides what goes on with the memory that is there. */
static int64_t lt_once_at_ = -1;

static bool lt_once_now_(void)
{
    if (lt_once_at_ < 0) return false;
    return lt_once_at_-- == 0;
}

static void *lt_once_alloc_(void *user, size_t size, size_t align)
{
    const LnvAllocator *a = lnv_default_allocator();
    LNV_UNUSED(user);
    return lt_once_now_() ? NULL : a->alloc(a->user, size, align);
}

static void *lt_once_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    const LnvAllocator *a = lnv_default_allocator();
    LNV_UNUSED(user);
    return lt_once_now_() ? NULL : a->realloc(a->user, ptr, old_size, new_size, align);
}

static void lt_fail_(LtEnv_ *e, bool once, int64_t at)
{
    if (once) lt_once_at_ = at;
    else lnv_tracking_allocator_fail_after(&e->tr, at);
}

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
    if (lm->arm != NULL) {
        lt_fail_(lm->arm, lm->arm_once, lm->arm_at);
        lm->arm = NULL;
    }
    if (lm->no_memory_for != NULL && strcmp(path, lm->no_memory_for) == 0) return LNV_ERR_OUT_OF_MEMORY;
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
    "  { Component; name = \"Long\"; params = { label = \"String\" };\n"
    "    { Column;\n"
    "      { Text; id = \"t\"; text = bind { \"fmt('<{0}{0}{0}>', param.label)\", fallback = \"FALLBACK\" }; };\n"
    "    };\n"
    "  };\n"
    "  { Component; name = \"LongOnce\"; params = { label = \"String\" };\n"
    "    { Column;\n"
    "      { Text; id = \"t\"; text = bind { \"fmt('<{0}{0}{0}>', param.label)\", fallback = \"FALLBACK\", mode = \"onetime\" }; };\n"
    "    };\n"
    "  };\n"
    "  { Component; name = \"Fields\"; params = { f = \"String\" };\n"
    "    { Column;\n"
    "      { TextField; id = \"f\"; text = bind { \"fmt(param.f, 1)\", mode = \"onetime\" }; };\n"
    "      { TextArea; id = \"a\"; text = bind { \"fmt(param.f, 1)\", mode = \"onetime\" }; };\n"
    "      { ComboBox; id = \"b\"; editable = true; text = bind { \"fmt(param.f, 1)\", mode = \"onetime\" }; };\n"
    "    };\n"
    "  };\n"
    "  { Component; name = \"Once\"; params = { f = \"String\" };\n"
    "    { Column;\n"
    "      { Text; id = \"v\"; text = bind { \"param.f\", mode = \"onetime\" }; };\n"
    "      { Text; id = \"vf\"; text = bind { \"param.f\", mode = \"onetime\", fallback = \"F\" }; };\n"
    "    };\n"
    "  };\n"
    "  { Component; name = \"Features\"; params = { f = \"String\" };\n"
    "    { Column;\n"
    "      { Text; id = \"p\"; fontFeatures = bind \"param.f\"; };\n"
    "      { Text; id = \"o\"; fontFeatures = bind { \"param.f\", mode = \"onetime\" }; };\n"
    "    };\n"
    "  };\n"
    "  { Component; name = \"Cond\"; params = { label = \"String\" };\n"
    "    { Column; when = bind \"shown\"; { Text; id = \"t\"; text = param \"label\"; when = bind \"shown\"; }; };\n"
    "  };\n"
    "  { Component; name = \"CondOuter\"; params = { label = \"String\" };\n"
    "    { Cond; label = param \"label\"; when = bind \"shown\"; };\n"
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
    static LnvAllocator base;
    LnvContextDesc cd = lnv_context_desc_default();
    memset(e, 0, sizeof(*e));
    base = *lnv_default_allocator();
    base.alloc = lt_once_alloc_;
    base.realloc = lt_once_realloc_;
    lt_once_at_ = -1;
    lnv_tracking_allocator_init(&e->tr, &base);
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
                                                      LNV_WIDGETS_PRO) == LNV_OK &&
           lnv_ui_register_widget_date_time_picker(e->ui) == LNV_OK && /* with Calendar */
           lnv_ui_register_widget_color_well(e->ui) == LNV_OK &&       /* with ColorPicker */
           lnv_ui_register_widget_font_picker(e->ui) == LNV_OK;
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

/* A date from a binding that is not one is an error of the binding too (RFC-0041 §6.1), and the user's choice goes back. */
static void test_lt_dates_from_binding(void)
{
    static const char src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\";\n"
        "  { Calendar; id = \"live\"; date = bind { \"day\", mode = \"twoway\" }; today = \"2026-12-25\"; };\n"
        "  { Calendar; id = \"safe\"; date = bind { \"day\", fallback = \"2020-02-20\" }; minDate = \"2020-01-01\"; };\n"
        "  { Calendar; id = \"once\"; date = bind { \"day\", mode = \"onetime\" }; toolTip = bind \"day\"; };\n"
        "}\n";
    LtEnv_ e;
    LnvValue v;
    LnvEvent ev;
    LNV_REQUIRE(lt_init_(&e));
    lt_set_(&e, "day", lt_str_("2026-12-24"));
    LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
    LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
    lt_pump_(&e);
    LNV_CHECK_EQ_INT(e.err.count, 0);
    LNV_CHECK(lt_text_is_(&e, "c/live", LNV_PROP_DATE, "2026-12-24"));
    LNV_CHECK(lt_text_is_(&e, "c/once", LNV_PROP_DATE, "2026-12-24"));
    LNV_CHECK(lt_text_is_(&e, "c/safe", LNV_PROP_MIN_DATE, "2020-01-01"));

    lt_set_(&e, "day", lt_str_("24.12.2026"));
    lt_pump_(&e);
    LNV_CHECK_EQ_INT(e.err.count, 2);
    LNV_CHECK_EQ_INT(e.err.error, LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(e.err.prop, LNV_PROP_DATE);
    LNV_CHECK(lt_text_is_(&e, "c/live", LNV_PROP_DATE, "2026-12-24"));
    LNV_CHECK(lt_text_is_(&e, "c/safe", LNV_PROP_DATE, "2020-02-20"));
    LNV_CHECK(lt_text_is_(&e, "c/once", LNV_PROP_TOOL_TIP, "24.12.2026"));

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    LNV_CHECK_OK(lnv_node_focus(e.ui, lt_find_(&e, "c/live"), LNV_FOCUS_PROGRAM));
    ev.u.key.key = LNV_KEY_RIGHT;
    LNV_CHECK_OK(lnv_ui_push_event(e.ui, &ev));
    ev.u.key.key = LNV_KEY_RETURN;
    LNV_CHECK_OK(lnv_ui_push_event(e.ui, &ev));
    lt_pump_(&e);
    LNV_CHECK_OK(lnv_store_get(e.store, "day", &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 10u && memcmp(v.u.str.ptr, "2026-12-25", 10u) == 0);
    lt_pump_(&e);   /* the other bindings hear of it in the next frame */
    LNV_CHECK(lt_text_is_(&e, "c/safe", LNV_PROP_DATE, "2026-12-25"));
    LNV_CHECK_EQ_INT(e.err.count, 2);
    lt_done_(&e);
}

/* As in the guide: a color and a font of the model, which gets what the user chooses. */
static void test_lt_color_and_font(void)
{
    static const char src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\";\n"
        "  { ColorWell; id = \"fill\"; color = bind { \"fill\", mode = \"twoway\" }; showAlpha = true; };\n"
        "  { ColorPicker; id = \"panel\"; color = \"#3b82f680\"; };\n"
        "  { ColorPicker; id = \"live\"; color = bind { \"fill\", mode = \"twoway\" }; };\n"
        "  { FontPicker; id = \"font\"; family = bind { \"font\", mode = \"twoway\" }; placeholder = \"Font\"; };\n"
        "}\n";
    LtEnv_ e;
    LnvValue v, arg;
    LNV_REQUIRE(lt_init_(&e));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_COLOR;
    v.u.color = lnv_color8(255u, 0u, 0u, 200u);
    lt_set_(&e, "fill", v);
    lt_set_(&e, "font", lt_str_("Not here"));
    LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
    LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
    lt_pump_(&e);
    LNV_CHECK_EQ_INT(e.err.count, 0);
    LNV_CHECK(lt_text_is_(&e, "c/font", LNV_PROP_FAMILY, "Not here"));
    LNV_CHECK_OK(lnv_node_get(e.ui, lt_find_(&e, "c/panel"), LNV_PROP_COLOR, &v));
    LNV_CHECK(v.u.color.r == 0x3Bu && v.u.color.b == 0xF6u && v.u.color.a == 0x80u);
    LNV_CHECK_OK(lnv_node_get(e.ui, lt_find_(&e, "c/fill"), LNV_PROP_COLOR, &v));
    LNV_CHECK(v.u.color.r == 255u && v.u.color.a == 200u);

    /* The hue, as a screen reader changes it: the model has it, and with it the button. */
    memset(&arg, 0, sizeof(arg));
    arg.type = LNV_VALUE_FLOAT;
    arg.u.f = 120.0f;
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(e.ui, lnv_semantic_id_virtual(lt_find_(&e, "c/live"), 3u), LNV_SEM_ACTION_SET_VALUE, &arg));
    lt_pump_(&e);
    LNV_CHECK_OK(lnv_store_get(e.store, "fill", &v));
    LNV_CHECK(v.type == LNV_VALUE_COLOR && v.u.color.r == 0u && v.u.color.g == 255u && v.u.color.a == 200u);
    LNV_CHECK_OK(lnv_node_get(e.ui, lt_find_(&e, "c/fill"), LNV_PROP_COLOR, &v));
    LNV_CHECK(v.u.color.g == 255u && v.u.color.a == 200u);
    LNV_CHECK_EQ_INT(e.err.count, 0);
    lt_done_(&e);
}

/* `parts` can be anywhere in the block, and it can be bound (RFC-0041 §7.1). */
static void test_lt_date_time_picker(void)
{
    static const char src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\";\n"
        "  { DateTimePicker; id = \"last\"; dateTime = \"14:30\"; maxDateTime = \"18:00\"; parts = \"time\"; };\n"
        "  { DateTimePicker; id = \"first\"; parts = \"time\"; dateTime = \"14:30\"; };\n"
        "  { DateTimePicker; id = \"live\"; dateTime = bind { \"at\", mode = \"twoway\" }; parts = \"time\"; };\n"
        "  { DateTimePicker; id = \"both\"; dateTime = bind \"at\"; parts = bind \"parts\"; };\n"
        "  { DateTimePicker; id = \"wrong\"; dateTime = \"14:30\"; parts = \"dateTime\"; };\n"
        "}\n";
    static const struct { const char *path; bool has; uint8_t hour; } want[] = {
        {"c/last", true, 14u}, {"c/first", true, 14u}, {"c/live", true, 9u}, {"c/both", true, 9u}, {"c/wrong", false, 0u},
    };
    LtEnv_ e;
    LnvValue v;
    LnvEvent ev;
    size_t i;
    LNV_REQUIRE(lt_init_(&e));
    lt_set_(&e, "at", lt_str_("09:15"));
    lt_set_(&e, "parts", lt_str_("time"));
    LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
    LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
    lt_pump_(&e);
    LNV_CHECK_EQ_INT(e.err.count, 0);
    for (i = 0u; i < sizeof(want) / sizeof(want[0]); ++i) {
        LnvDateTime at;
        bool has = false;
        LNV_CHECK_OK(lnv_date_time_picker_get_value(e.ui, lt_find_(&e, want[i].path), &at, &has));
        if (has != want[i].has || at.time.hour != want[i].hour) lnv_test_failf(__FILE__, __LINE__, "%s: %d %u", want[i].path, (int)has, (unsigned)at.time.hour);
    }

    /* A step goes to the model; a text that is no time is an error of the binding, and the box keeps what it had. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    LNV_CHECK_OK(lnv_node_focus(e.ui, lt_find_(&e, "c/live"), LNV_FOCUS_TAB));
    ev.u.key.key = LNV_KEY_UP;
    LNV_CHECK_OK(lnv_ui_push_event(e.ui, &ev));
    lt_pump_(&e);
    LNV_CHECK_OK(lnv_store_get(e.store, "at", &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && v.u.str.len == 5u && memcmp(v.u.str.ptr, "10:15", 5u) == 0);
    lt_pump_(&e);
    LNV_CHECK(lt_text_is_(&e, "c/both", LNV_PROP_DATE_TIME, "10:15"));
    LNV_CHECK_EQ_INT(e.err.count, 0);
    lt_set_(&e, "at", lt_str_("quarter past ten"));
    lt_pump_(&e);
    LNV_CHECK_EQ_INT(e.err.count, 2);
    LNV_CHECK_EQ_U64(e.err.prop, LNV_PROP_DATE_TIME);
    LNV_CHECK(lt_text_is_(&e, "c/live", LNV_PROP_DATE_TIME, "10:15"));
    lt_done_(&e);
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
                LNV_CHECK(strstr(lnv_node_get_string(e.ui, focused, LNV_PROP_TEXT, NULL), "en:") != NULL);
            }
            lt_done_(&e);
        }
    }
}

static void lt_key_(LtEnv_ *e, LnvKey key, uint32_t mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    e->t += 1000000LL;
    ev.timestamp_ns = e->t;
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    lt_pump_(e);
}

/* A text that the user has not touched changes, and what is selected in it stays as far as the new text goes. */
static void test_lt_retranslate_keeps_selection(void)
{
    static const char src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\";\n"
        "  { TextField; id = \"f1\"; text = tr(\"name\"); };\n"
        "  { TextField; id = \"f2\"; text = tr(\"name\", bind \"n\"); };\n"
        "  { TextArea; id = \"a1\"; text = tr(\"name\"); };\n"
        "  { TextArea; id = \"a2\"; text = tr(\"name\", bind \"n\"); };\n"
        "  { ComboBox; id = \"b1\"; editable = true; text = tr(\"name\"); };\n"
        "}\n";
    static const char *const paths[] = {"c/f1", "c/f2", "c/a1", "c/a2", "c/b1"};
    size_t i;
    for (i = 0u; i < sizeof(paths) / sizeof(paths[0]); ++i) {
        LnvSemanticInfo si = lnv_semantic_info_init();
        LtEnv_ e;
        LnvNode n;
        LNV_REQUIRE(lt_init_(&e));
        lt_tr_on_(&e);
        lt_set_(&e, "n", lt_int_(1));
        LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        lt_pump_(&e);
        n = lt_find_(&e, paths[i]);
        if (lnv_node_widget(e.ui, n) == LNV_WIDGET_COMBO_BOX) n = lnv_node_first_child(e.ui, n);
        LNV_CHECK_OK(lnv_node_focus(e.ui, n, LNV_FOCUS_PROGRAM));
        lt_pump_(&e);
        lt_key_(&e, LNV_KEY_HOME, 0u);
        lt_key_(&e, LNV_KEY_RIGHT, 0u);
        lt_key_(&e, LNV_KEY_RIGHT, LNV_MOD_SHIFT);
        lt_key_(&e, LNV_KEY_RIGHT, LNV_MOD_SHIFT);
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(n), &si));
        LNV_CHECK_EQ_U64(si.text_sel_start, 1u);
        LNV_CHECK_EQ_U64(si.text_sel_end, 3u);
        e.lang = "de";
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        lt_pump_(&e);
        LNV_CHECK(strncmp(lnv_node_get_string(e.ui, n, LNV_PROP_TEXT, NULL), "de:name", 7u) == 0);
        si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(n), &si));
        LNV_CHECK_EQ_U64(si.text_sel_start, 1u);
        LNV_CHECK_EQ_U64(si.text_sel_end, 3u);
        LNV_CHECK_EQ_U64(lnv_ui_focused(e.ui).id, n.id);
        /* The new text is shorter: "\xc3\xa4:" and the key, where 1 is inside the first character. */
        e.lang = "\xc3\xa4";
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(n), &si));
        LNV_CHECK_EQ_U64(si.text_sel_start, 0u);
        LNV_CHECK_EQ_U64(si.text_sel_end, 3u);
        LNV_CHECK_OK(lnv_node_set_string(e.ui, n, LNV_PROP_TEXT, "ab"));
        si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(n), &si));
        LNV_CHECK_EQ_U64(si.text_sel_start, 0u);
        LNV_CHECK_EQ_U64(si.text_sel_end, 2u);
        lt_done_(&e);
    }
}

/* What a widget cuts off is not what the user has typed. */
static void test_lt_retranslate_max_length(void)
{
    static const char src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\";\n"
        "  { TextField; id = \"f\"; maxLength = 8; text = tr(\"longer than eight\"); };\n"
        "  { TextArea; id = \"a1\"; maxLength = 8; text = tr(\"longer than eight\"); };\n"
        "  { TextArea; id = \"a2\"; maxLength = 8; text = tr(\"longer than eight\", bind \"n\"); };\n"
        "}\n";
    static const char *const langs[] = {"de", "fr", "de"};
    LtEnv_ e;
    size_t i;
    LNV_REQUIRE(lt_init_(&e));
    lt_tr_on_(&e);
    lt_set_(&e, "n", lt_int_(1));
    LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
    LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
    lt_pump_(&e);
    LNV_CHECK(lt_text_is_(&e, "c/a1", LNV_PROP_TEXT, "en:longe"));
    for (i = 0u; i < sizeof(langs) / sizeof(langs[0]); ++i) {
        static const LtWant_ want[] = {{"c/a1", "@longe"}, {"c/a2", "@longe"}};
        e.lang = langs[i];
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        LNV_CHECK(lt_all_(&e, want, 2u));
        LNV_CHECK(strncmp(lnv_node_get_string(e.ui, lt_find_(&e, "c/f"), LNV_PROP_TEXT, NULL), langs[i], 2u) == 0);
        lt_pump_(&e);
    }
    /* But if the user types, it is theirs. */
    LNV_CHECK_OK(lnv_node_focus(e.ui, lt_find_(&e, "c/a1"), LNV_FOCUS_PROGRAM));
    lt_pump_(&e);
    lt_key_(&e, LNV_KEY_BACKSPACE, 0u);
    lt_key_(&e, LNV_KEY_END, 0u);
    lt_key_(&e, LNV_KEY_BACKSPACE, 0u);
    e.lang = "fr";
    LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
    LNV_CHECK(strncmp(lnv_node_get_string(e.ui, lt_find_(&e, "c/a1"), LNV_PROP_TEXT, NULL), "fr", 2u) != 0);
    lt_done_(&e);
}

/* The language itself is the value. */
static LnvResult lt_lang_only_(void *user, const char *key, const LnvValue *args, uint32_t arg_count, LnvStrBuf *out)
{
    const LtEnv_ *e = (const LtEnv_ *)user;
    LNV_UNUSED(key);
    LNV_UNUSED(args);
    LNV_UNUSED(arg_count);
    return lnv_strbuf_append(out, lnv_str_make(e->lang, strlen(e->lang)));
}

/* A value for fontFeatures that is wrong in some languages: reported in each of them, also in the first, and right again
 * in the next that is right. */
static void test_lt_retranslate_wrong_features(void)
{
    static const char src[] =
        "--! lnvl 1\n{ Column; id = \"c\"; uses = { \"res://lib.lnvl\" };\n"
        "  { Features; id = \"x\"; f = tr(\"k\"); };\n"
        "  { Text; id = \"args\"; fontFeatures = tr(\"k\", bind \"n\"); };\n"
        "  { Text; id = \"key\"; fontFeatures = tr(\"k\"); };\n"
        "  { Text; id = \"two\"; fontFeatures = bind { \"missing\", mode = \"twoway\", fallback = tr(\"k\") }; };\n"
        "}\n";
    static const char *const paths[] = {"c/x/p", "c/x/o", "c/args", "c/key", "c/two"};
    static const char *const langs[] = {"zero", "wrong", "wrong too", "tnum", "wrong", "onum"};
    size_t first, i, k;
    for (first = 0u; first < 2u; ++first) {
        const char *good = first == 0u ? "zero" : "";
        LtEnv_ e;
        LNV_REQUIRE(lt_init_(&e));
        e.hooks.resolve_tr = lt_lang_only_;
        e.hooks.user = &e;
        e.lang = langs[first];
        LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, false) == LNV_OK); /* without a model a two-way binding has its fallback */
        lt_pump_(&e);
        LNV_CHECK_EQ_INT(e.err.count, first == 0u ? 0 : 5);
        for (i = 1u; i < sizeof(langs) / sizeof(langs[0]); ++i) {
            const bool wrong = strncmp(langs[i], "wrong", 5u) == 0;
            if (!wrong) good = langs[i];
            e.err.count = 0;
            e.lang = langs[i];
            LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
            lt_pump_(&e);
            if (e.err.count != (wrong ? 5 : 0)) {
                lnv_test_failf(__FILE__, __LINE__, "from %s to \"%s\": %d errors", langs[first], langs[i], e.err.count);
            }
            for (k = 0u; k < sizeof(paths) / sizeof(paths[0]); ++k) {
                if (!lt_text_is_(&e, paths[k], LNV_PROP_FONT_FEATURES, good)) {
                    lnv_test_failf(__FILE__, __LINE__, "from %s to \"%s\": %s", langs[first], langs[i], paths[k]);
                }
            }
        }
        /* What the application has set stays, also where the layout had nothing to set. */
        LNV_CHECK_OK(lnv_node_set_string(e.ui, lt_find_(&e, "c/key"), LNV_PROP_FONT_FEATURES, "ss01"));
        e.lang = "lnum";
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        LNV_CHECK(lt_text_is_(&e, "c/key", LNV_PROP_FONT_FEATURES, "ss01"));
        lt_done_(&e);
    }
    {
        LtEnv_ e;
        LNV_REQUIRE(lt_init_(&e));
        e.hooks.resolve_tr = lt_lang_only_;
        e.hooks.user = &e;
        e.lang = "wrong";
        LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, false) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(e.ui, lt_find_(&e, "c/key"), LNV_PROP_FONT_FEATURES, "ss01"));
        e.lang = "lnum";
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        LNV_CHECK(lt_text_is_(&e, "c/key", LNV_PROP_FONT_FEATURES, "ss01"));
        lt_done_(&e);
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
        "  { TextArea; id = \"a1\"; text = tr(\"note\"); };\n"
        "  { TextArea; id = \"a2\"; text = tr(\"note\", bind \"plain\"); };\n"
        "  { TextArea; id = \"a3\"; text = tr(\"longer\"); maxLength = 6; };\n"
        "  { ComboBox; id = \"b\"; editable = true; text = tr(\"name\"); };\n"
        "}\n";
    static const LtWant_ want[] = {
        {"c/a1", "@note"}, {"c/a2", "@note(P)"}, {"c/a3", "@lon"}, {"c/b", "@name"},
        {"c/hello", "@hello"}, {"c/args", "@greet(P)"}, {"c/fb", "@none"}, {"c/w/own", "@title"}, {"c/w/in/p", "@title"},
        {"c/w/in/expr", "<@title>"}, {"c/w/in/tr", "@in(@title)"}, {"c/o/p", "@title"}, {"c/o/extra", "@extra"},
        {"c/o/once", "@title"}, {"c/o/trb", "@inb(@title)"},
    };
    const char *langs[2] = {NULL, "de"};
    char other[3] = "aa"; /* always a new language, whose texts are nowhere yet */
    LtEnv_ e;
    int round;
    LNV_REQUIRE(lt_init_(&e));
    lt_tr_on_(&e);
    lt_set_(&e, "plain", lt_str_("P"));
    LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
    LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
    lt_pump_(&e);
    for (round = 0; round < 4; ++round) {
        const int to = round % 2; /* German has a node more */
        const bool once = round >= 2;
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
            lt_fail_(&e, once, at);
            r = lnv_layout_instance_retranslate(e.inst);
            lt_fail_(&e, once, -1);
            lnv_tracking_allocator_stats(&e.tr, &st1);
            done = st0.failed_count == st1.failed_count;
            if (r != (done ? LNV_OK : LNV_ERR_OUT_OF_MEMORY)) {
                lnv_test_failf(__FILE__, __LINE__, "to %s, once %d, allocation %d: %d", e.lang, (int)once, (int)at, (int)r);
            }
            if (!done) failed++;
            lt_pump_(&e);
            LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
            if (!lt_all_(&e, want, sizeof(want) / sizeof(want[0]))) {
                lnv_test_failf(__FILE__, __LINE__, "to %s, once %d, allocation %d", e.lang, (int)once, (int)at);
            }
            LNV_CHECK_EQ_INT((int)lnv_node_is_null(lt_find_(&e, "c/o/german")), 1 - to);
        }
        if (!done || failed < 10) {
            lnv_test_failf(__FILE__, __LINE__, "to %s: %d failures, the end %d", e.lang, failed, (int)done);
        }
    }
    lt_done_(&e);
}

/* No memory for an expression is no reason to show its fallback, although there is memory for that. */
static void test_lt_retranslate_fallback_out_of_memory(void)
{
    /* One of them at a time: the first that is evaluated makes room for all that follow. */
    static const char *const srcs[2] = {
        "--! lnvl 1\n{ Column; id = \"c\"; uses = { \"res://lib.lnvl\" }; { Long; id = \"x\"; label = tr(\"title\"); }; }\n",
        "--! lnvl 1\n{ Column; id = \"c\"; uses = { \"res://lib.lnvl\" }; { LongOnce; id = \"x\"; label = tr(\"title\"); }; }\n"};
    static char big[9000]; /* needs more room than the buffers have */
    int k;
    memset(big, 'z', sizeof(big) - 1u);
    for (k = 0; k < 2; ++k) {
        int64_t at;
        bool done = false;
        int failed = 0;
        for (at = 0; at < 100 && !done; ++at) {
            LnvAllocStats st0, st1;
            LtEnv_ e;
            LnvResult r;
            const char *t;
            LNV_REQUIRE(lt_init_(&e));
            lt_tr_on_(&e);
            LNV_REQUIRE(lt_load_(&e, srcs[k]) == LNV_OK);
            LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
            lt_pump_(&e);
            e.lang = big;
            lnv_tracking_allocator_stats(&e.tr, &st0);
            lt_fail_(&e, true, at);
            r = lnv_layout_instance_retranslate(e.inst);
            lt_fail_(&e, true, -1);
            lnv_tracking_allocator_stats(&e.tr, &st1);
            done = st0.failed_count == st1.failed_count;
            if (!done) failed++;
            LNV_CHECK_EQ_INT(r, done ? LNV_OK : LNV_ERR_OUT_OF_MEMORY);
            t = lnv_node_get_string(e.ui, lt_find_(&e, "c/x/t"), LNV_PROP_TEXT, NULL);
            if (strncmp(t, "<en:title", 9u) != 0 && strncmp(t, "<zzz", 4u) != 0) {
                lnv_test_failf(__FILE__, __LINE__, "%d, allocation %d: \"%.12s\"", k, (int)at, t);
            }
            LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
            LNV_CHECK(strncmp(lnv_node_get_string(e.ui, lt_find_(&e, "c/x/t"), LNV_PROP_TEXT, NULL), "<zzz", 4u) == 0);
            lt_done_(&e);
        }
        LNV_CHECK(done && failed >= 4);
    }
}

/* The layout had nothing that it could set, and the user has typed or is in the middle of it: that stays, also where the
 * next language has something to set. */
static void test_lt_retranslate_keeps_typed_text(void)
{
    static const char src[] =
        "--! lnvl 1\n{ Column; id = \"c\"; uses = { \"res://lib.lnvl\" };\n"
        "  { Fields; id = \"x\"; f = tr(\"k\"); };\n"
        "  { TextField; id = \"f1\"; text = tr(\"k\"); };\n"
        "  { TextArea; id = \"a1\"; text = tr(\"k\"); };\n"
        "  { ComboBox; id = \"b1\"; editable = true; text = tr(\"k\"); };\n"
        "  { TextField; id = \"f2\"; text = bind { \"missing\", mode = \"twoway\", fallback = tr(\"k\") }; };\n"
        "  { TextArea; id = \"a2\"; text = bind { \"missing\", mode = \"twoway\", fallback = tr(\"k\") }; };\n"
        "  { ComboBox; id = \"b2\"; editable = true; text = bind { \"missing\", mode = \"twoway\", fallback = tr(\"k\") }; };\n"
        "}\n";
    /* Not UTF-8, and not a pattern for fmt. */
    static const struct { const char *lang, *path; } cases[] = {
        {"\xFF\xFE", "c/f1"}, {"\xFF\xFE", "c/a1"}, {"\xFF\xFE", "c/b1"}, {"\xFF\xFE", "c/f2"}, {"\xFF\xFE", "c/a2"},
        {"\xFF\xFE", "c/b2"}, {"{x", "c/x/f"}, {"{x", "c/x/a"}, {"{x", "c/x/b"}};
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int what; /* 0: nothing is typed, 1: a text, 2: a composition has begun */
        for (what = 0; what < 3; ++what) {
            LtEnv_ e;
            LnvNode n, field;
            const char *t;
            LNV_REQUIRE(lt_init_(&e));
            e.hooks.resolve_tr = lt_lang_only_;
            e.hooks.user = &e;
            e.lang = cases[i].lang;
            LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
            LNV_REQUIRE(lt_make_(&e, false) == LNV_OK);
            lt_pump_(&e);
            n = lt_find_(&e, cases[i].path);
            field = lnv_node_widget(e.ui, n) == LNV_WIDGET_COMBO_BOX ? lnv_node_first_child(e.ui, n) : n;
            LNV_CHECK(strcmp(lnv_node_get_string(e.ui, n, LNV_PROP_TEXT, NULL), "") == 0);
            LNV_CHECK_OK(lnv_node_focus(e.ui, field, LNV_FOCUS_PROGRAM));
            lt_pump_(&e);
            if (what > 0) lt_type_(&e, what == 1 ? LNV_EVENT_TEXT_INPUT : LNV_EVENT_TEXT_EDITING, "zz");
            e.lang = "good";
            LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
            lt_pump_(&e);
            t = lnv_node_get_string(e.ui, what == 0 ? n : field, LNV_PROP_TEXT, NULL);
            if (strcmp(t, what == 0 ? "good" : (what == 1 ? "zz" : "")) != 0) {
                lnv_test_failf(__FILE__, __LINE__, "%s, %d: \"%s\"", cases[i].path, what, t);
            }
            lt_done_(&e);
        }
    }
}

/* A text that a property does not take is no reason not to make the layout: it is reported, and tried again in the next
 * language. The same in a layout that is loaded again, where the property has the text from before. */
static void test_lt_wrong_text_at_first(void)
{
    static const char src[] =
        "--! lnvl 1\n{ Column; id = \"c\"; uses = { \"res://lib.lnvl\" };\n"
        "  { Once; id = \"x\"; f = tr(\"k\"); };\n"
        "  { Text; id = \"key\"; text = tr(\"k\"); };\n"
        "  { Text; id = \"two\"; text = bind { \"missing\", mode = \"twoway\", fallback = tr(\"k\") }; };\n"
        "  { Text; id = \"one\"; text = bind { \"missing\", mode = \"onetime\", fallback = tr(\"k\") }; };\n"
        "}\n";
    static const char before[] =
        "--! lnvl 1\n{ Column; id = \"c\"; uses = { \"res://lib.lnvl\" };\n"
        "  { Once; id = \"x\"; f = \"old\"; };\n"
        "  { Text; id = \"key\"; text = \"old\"; };\n"
        "  { Text; id = \"two\"; text = \"old\"; };\n"
        "  { Text; id = \"one\"; text = \"old\"; };\n"
        "}\n";
    static const char *const paths[] = {"c/x/v", "c/x/vf", "c/key", "c/two", "c/one"};
    int patched;
    for (patched = 0; patched < 2; ++patched) {
        LtEnv_ e;
        size_t i;
        LNV_REQUIRE(lt_init_(&e));
        e.hooks.resolve_tr = lt_lang_only_;
        e.hooks.user = &e;
        e.lang = "\xFF\xFE";
        LNV_REQUIRE(lt_load_(&e, patched == 1 ? before : src) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, false) == LNV_OK);
        if (patched == 1) {
            LnvLayoutDoc *first = e.doc;
            lt_pump_(&e);
            LNV_CHECK_EQ_INT(e.err.count, 0);
            LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
            LNV_REQUIRE(lnv_layout_apply_patch(e.inst, e.doc, NULL) == LNV_OK);
            lnv_layout_doc_release(first);
        }
        lt_pump_(&e);
        LNV_CHECK_EQ_INT(e.err.count, 5);
        LNV_CHECK(lt_text_is_(&e, "c/x/vf", LNV_PROP_TEXT, "F"));
        for (i = 2u; i < 5u; ++i) LNV_CHECK(lt_text_is_(&e, paths[i], LNV_PROP_TEXT, patched == 1 ? "old" : ""));
        e.err.count = 0;
        e.lang = "good";
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        for (i = 0u; i < 5u; ++i) LNV_CHECK(lt_text_is_(&e, paths[i], LNV_PROP_TEXT, "good"));
        LNV_CHECK_EQ_INT(e.err.count, 0);
        e.lang = "\xFE";
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        LNV_CHECK_EQ_INT(e.err.count, 5);
        for (i = 0u; i < 5u; ++i) LNV_CHECK(lt_text_is_(&e, paths[i], LNV_PROP_TEXT, "good"));
        e.lang = "again";
        LNV_CHECK_OK(lnv_layout_instance_retranslate(e.inst));
        for (i = 0u; i < 5u; ++i) LNV_CHECK(lt_text_is_(&e, paths[i], LNV_PROP_TEXT, "again"));
        lt_done_(&e);
    }
}

/* No memory for a fallback while the layout is made: the layout is not made, or it has the text. */
static void test_lt_fallback_out_of_memory_at_first(void)
{
    static const char *const srcs[] = {
        "--! lnvl 1\n{ Column; id = \"c\"; { TextField; id = \"w\"; text = bind { \"x\", mode = \"twoway\", fallback = tr(\"a longer key for the text\") }; }; }\n",
        "--! lnvl 1\n{ Column; id = \"c\"; { TextArea; id = \"w\"; text = bind { \"x\", mode = \"twoway\", fallback = tr(\"a longer key for the text\") }; }; }\n",
        "--! lnvl 1\n{ Column; id = \"c\"; { TextArea; id = \"w\"; text = bind { \"x\", mode = \"onetime\", fallback = tr(\"a longer key for the text\") }; }; }\n"};
    size_t k;
    for (k = 0u; k < sizeof(srcs) / sizeof(srcs[0]); ++k) {
        int once;
        for (once = 0; once < 2; ++once) {
            int64_t at;
            bool done = false;
            int failed = 0;
            for (at = 0; at < 200 && !done; ++at) {
                LnvAllocStats st0, st1;
                LtEnv_ e;
                LnvResult r;
                LNV_REQUIRE(lt_init_(&e));
                lt_tr_on_(&e);
                LNV_REQUIRE(lt_load_(&e, srcs[k]) == LNV_OK);
                lnv_tracking_allocator_stats(&e.tr, &st0);
                lt_fail_(&e, once == 1, at);
                r = lt_make_(&e, false);
                lt_fail_(&e, once == 1, -1);
                lnv_tracking_allocator_stats(&e.tr, &st1);
                done = st0.failed_count == st1.failed_count;
                if (r != LNV_OK) {
                    failed++;
                    LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                } else if (!lt_text_is_(&e, "c/w", LNV_PROP_TEXT, "en:a longer key for the text")) {
                    lnv_test_failf(__FILE__, __LINE__, "%d, once %d, allocation %d: made without the text", (int)k, once, (int)at);
                }
                lt_done_(&e);
            }
            LNV_CHECK(done && failed >= 10);
        }
    }
}

/* The id that the reference gives to a component belongs to its root, also if a condition builds that later. */
static void test_lt_component_id_and_condition(void)
{
    static const char src[] = "--! lnvl 1\n{ Column; id = \"c\"; uses = { \"res://lib.lnvl\" };\n"
                              "  { Cond; id = \"one\"; label = \"1\"; }; { CondOuter; id = \"two\"; label = \"2\"; }; }\n";
    int first, i;
    for (first = 0; first < 2; ++first) {
        LnvValue v;
        LtEnv_ e;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_BOOL;
        v.u.b = first == 1;
        LNV_REQUIRE(lt_init_(&e));
        lt_set_(&e, "shown", v);
        LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        lt_pump_(&e);
        for (i = 0; i < 4; ++i) {
            LNV_CHECK_EQ_INT((int)lnv_node_is_null(lt_find_(&e, "c/one")), v.u.b ? 0 : 1);
            LNV_CHECK_EQ_INT((int)lnv_node_is_null(lt_find_(&e, "c/two")), v.u.b ? 0 : 1);
            LNV_CHECK_EQ_INT((int)lnv_node_is_null(lt_find_(&e, "c/two/t")), v.u.b ? 0 : 1); /* it keeps its own */
            v.u.b = !v.u.b;
            lt_set_(&e, "shown", v);
            lt_pump_(&e);
        }
        lt_done_(&e);
    }
}

/* The application gives a ComboBox its items after the layout has been made. Until then the item that is to be selected is
 * not there, and that must not reach the model. */
static void test_lt_combo_box_before_its_items(void)
{
    static const char *const items[] = {"red", "green", "blue"};
    static const struct { const char *props, *text, *shown; int want; } cases[] = {
        {"editable = true; selectedIndex = bind { \"i\", mode = \"twoway\" }", "", "blue", 2},
        {"editable = true; selectedIndex = bind \"i\"", "", "blue", 2},
        {"editable = true; selectedIndex = 2", "", "blue", 2},
        {"selectedIndex = bind { \"i\", mode = \"twoway\" }", "", "blue", 2},
        {"filterable = true; selectedIndex = bind { \"i\", mode = \"twoway\" }", "", "blue", 2},
        /* a text that is no item is the text of the user */
        {"editable = true; selectedIndex = bind { \"i\", mode = \"twoway\" }; text = bind { \"s\", mode = \"twoway\" }", "pink", "pink", 2},
        {"editable = true; selectedIndex = bind { \"i\", mode = \"twoway\" }; text = bind { \"s\", mode = \"twoway\" }", "blue", "blue", 2},
        {"editable = true; selectedIndex = 2; text = bind \"s\"", "pink", "pink", 2},
        {"editable = true; text = bind \"s\"", "pink", "pink", -1},
        {"editable = true; text = bind \"s\"", "green", "green", 1}};
    size_t k;
    for (k = 0u; k < sizeof(cases) / sizeof(cases[0]); ++k) {
        LtEnv_ e;
        LnvNode c;
        LnvValue i, t;
        LnvSemanticInfo info = lnv_semantic_info_init();
        char src[300];
        int before, after;
        (void)snprintf(src, sizeof(src), "--! lnvl 1\n{ Column; id = \"c\"; { ComboBox; id = \"b\"; %s; }; }\n", cases[k].props);
        LNV_REQUIRE(lt_init_(&e));
        lt_set_(&e, "i", lt_int_(2));
        lt_set_(&e, "s", lt_str_(cases[k].text));
        LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        lt_pump_(&e);
        c = lt_find_(&e, "c/b");
        before = (int)lnv_node_get_int(e.ui, c, LNV_PROP_SELECTED_INDEX);
        LNV_CHECK_OK(lnv_combo_box_set_items(e.ui, c, items, 3u));
        lt_pump_(&e);
        after = (int)lnv_node_get_int(e.ui, c, LNV_PROP_SELECTED_INDEX);
        LNV_CHECK_OK(lnv_ui_semantic_info(e.ui, lnv_semantic_id_node(c), &info));
        memset(&i, 0, sizeof(i));
        memset(&t, 0, sizeof(t));
        LNV_CHECK_OK(lnv_store_get(e.store, "i", &i));
        LNV_CHECK_OK(lnv_store_get(e.store, "s", &t));
        if (before != (cases[k].want == 1 ? -1 : cases[k].want) || after != cases[k].want || i.u.i != 2 ||
            t.u.str.len != strlen(cases[k].text) || memcmp(t.u.str.ptr, cases[k].text, t.u.str.len) != 0 || info.base.value_text == NULL || strcmp(info.base.value_text, cases[k].shown) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "%s: %d, then %d, the model has %d and \"%.*s\", \"%s\" is shown", cases[k].props, before,
                           after, (int)i.u.i, (int)t.u.str.len, t.u.str.ptr, info.base.value_text != NULL ? info.base.value_text : "(nothing)");
        }
        lt_done_(&e);
    }
}

/* No memory while a binding is evaluated: the update says so, no fallback and no key takes the place of the text, and the
 * next update has the new one. */
static void test_lt_bindings_out_of_memory(void)
{
    static const char src[] =
        "--! lnvl 1\n"
        "{ Column; id = \"c\";\n"
        "  { Text; id = \"plain\"; text = bind { \"s\", fallback = \"FALLBACK\" }; };\n"
        "  { Text; id = \"fmt\"; text = bind { \"fmt('<{0}{0}{0}>', s)\", fallback = \"FALLBACK\" }; };\n"
        "  { Text; id = \"tr\"; text = tr(\"key\", bind \"s\"); };\n"
        "  { Text; id = \"trf\"; text = tr(\"key\", bind \"fmt('{0}{0}', s)\"); };\n"
        "  { TextArea; id = \"area\"; text = bind \"s\"; };\n"
        "  { ComboBox; id = \"combo\"; editable = true; text = bind \"s\"; };\n"
        "}\n";
    static const char *const paths[] = {"c/plain", "c/fmt", "c/tr", "c/trf", "c/area", "c/combo"};
    static char longer[700];
    int once;
    memset(longer, 'z', sizeof(longer) - 1u);
    for (once = 0; once < 2; ++once) {
        int64_t at;
        bool done = false;
        int failed = 0;
        for (at = 0; at < 300 && !done; ++at) {
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            LnvAllocStats st0, st1;
            LtEnv_ e;
            LnvResult r;
            size_t i;
            LNV_REQUIRE(lt_init_(&e));
            lt_tr_on_(&e);
            lt_set_(&e, "s", lt_str_("one"));
            LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
            LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
            lt_pump_(&e);
            lt_set_(&e, "s", lt_str_(longer));
            e.t += 16 * LNV_NS_PER_MS;
            fi.width = 400.0f;
            fi.height = 300.0f;
            fi.content_scale = 1.0f;
            fi.time_ns = e.t;
            LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
            lnv_tracking_allocator_stats(&e.tr, &st0);
            lt_fail_(&e, once == 1, at);
            r = lnv_ui_update(e.ui);
            lt_fail_(&e, once == 1, -1);
            lnv_tracking_allocator_stats(&e.tr, &st1);
            done = st0.failed_count == st1.failed_count;
            if (!done) failed++;
            if (r != (done ? LNV_OK : LNV_ERR_OUT_OF_MEMORY)) {
                lnv_test_failf(__FILE__, __LINE__, "once %d, allocation %d: %d", once, (int)at, (int)r);
            }
            for (i = 0u; i < sizeof(paths) / sizeof(paths[0]); ++i) {
                const char *t = lnv_node_get_string(e.ui, lt_find_(&e, paths[i]), LNV_PROP_TEXT, NULL);
                if (strstr(t, "one") == NULL && strstr(t, "zzz") == NULL) {
                    lnv_test_failf(__FILE__, __LINE__, "once %d, allocation %d: %s is \"%.20s\"", once, (int)at, paths[i], t);
                }
            }
            lt_pump_(&e);
            for (i = 0u; i < sizeof(paths) / sizeof(paths[0]); ++i) {
                LnvNode n = lt_find_(&e, paths[i]);
                const char *t = lnv_node_get_string(e.ui, n, LNV_PROP_TEXT, NULL);
                if (i == 5u) t = lnv_node_get_string(e.ui, lnv_node_first_child(e.ui, n), LNV_PROP_TEXT, NULL);
                if (strstr(t, i == 2u || i == 3u ? "(zzzzz" : longer) == NULL) { /* lt_resolve_tr_ cuts long arguments */
                    lnv_test_failf(__FILE__, __LINE__, "once %d, allocation %d, afterwards: %s is \"%.20s\"", once, (int)at, paths[i], t);
                }
            }
            LNV_CHECK_EQ_INT(e.err.count, 0);
            lt_done_(&e);
        }
        LNV_CHECK(done && failed >= 10);
    }
}

static const char lt_structure_src_[] =
    "--! lnvl 1\n"
    "{ Column; id = \"c\";\n"
    "  { Column; id = \"when\"; when = bind \"show\"; { Text; id = \"t\"; text = bind \"rows[0].name\"; };\n"
    "    { Text; id = \"inner\"; when = bind \"plain\"; text = \"inner\"; }; };\n"
    "  { Text; id = \"also\"; when = bind \"show\"; text = \"also\"; };\n"
    "  { Column; id = \"rows\"; { Repeat; items = bind \"rows\"; key = \"id\"; { Text; text = bind \"item.name\"; }; }; };\n"
    "}\n";

static LnvValue lt_bool_(bool b)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BOOL;
    v.u.b = b;
    return v;
}

static bool lt_structure_open_(LtEnv_ *e, bool show)
{
    if (!lt_init_(e)) return false;
    lt_main_model_(e);
    lt_set_(e, "rows[2].id", lt_str_("c"));
    lt_set_(e, "rows[2].name", lt_str_("C"));
    lt_set_(e, "rows[3].id", lt_str_("d"));
    lt_set_(e, "rows[3].name", lt_str_("D"));
    lt_set_(e, "show", lt_bool_(show));
    lt_set_(e, "plain", lt_bool_(false));
    if (lt_load_(e, lt_structure_src_) != LNV_OK || lt_make_(e, true) != LNV_OK) return false;
    lt_pump_(e);
    lt_pump_(e);
    return true;
}

/* The layout has no memory for what follows from this. Returns whether a request has failed. */
static bool lt_set_without_memory_(LtEnv_ *e, const char *path, LnvValue v, bool once, int64_t at)
{
    LnvAllocStats st0, st1;
    lnv_tracking_allocator_stats(&e->tr, &st0);
    e->model.arm = e;
    e->model.arm_once = once;
    e->model.arm_at = at;
    lt_set_(e, path, v);
    LNV_CHECK(e->model.arm == NULL);
    lt_fail_(e, once, -1);
    lnv_tracking_allocator_stats(&e->tr, &st1);
    return st0.failed_count != st1.failed_count;
}

/* The names in the rows, one letter each */
static bool lt_rows_are_(const LtEnv_ *e, const char *want)
{
    LnvNode row = lnv_node_first_child(e->ui, lt_find_(e, "c/rows"));
    char got[8] = "";
    size_t n = 0u;
    for (; row.id != 0u && n + 1u < sizeof(got); row = lnv_node_next_sibling(e->ui, row)) {
        const char *t = lnv_node_get_string(e->ui, row, LNV_PROP_TEXT, NULL);
        got[n++] = t != NULL && t[0] != '\0' ? t[0] : '?';
    }
    if (strcmp(got, want) == 0) return true;
    printf("  rows \"%s\", not \"%s\"\n", got, want);
    return false;
}

/* No memory for the nodes that a `when` or a Repeat needs now: the application is told, the rest is done, and the next update
 * with memory makes up for it. */
static void test_lt_structure_out_of_memory(void)
{
    enum { NEXT_UPDATE, SECOND_UPDATE, NEVER, HOWS };
    int kind, once, how;
    for (kind = 0; kind < 2; ++kind) {
        for (once = 0; once < 2; ++once) {
            for (how = 0; how < HOWS; ++how) {
                int64_t at;
                bool done = false;
                int failed = 0;
                for (at = 0; at < 300 && !done; ++at) {
                    LtEnv_ e;
                    int64_t when;
                    int told;
                    LNV_REQUIRE(lt_structure_open_(&e, false));
                    done = !(kind == 0 ? lt_set_without_memory_(&e, "show", lt_bool_(true), once == 1, at)
                                       : lt_set_without_memory_(&e, "rows.count", lt_int_(4), once == 1, at));
                    told = e.err.count;
                    if (told > 0) {
                        failed++;
                        LNV_CHECK_EQ_INT(e.err.error, LNV_ERR_OUT_OF_MEMORY);
                        LNV_CHECK(lnv_ui_needs_frame(e.ui, &when));
                        if (kind == 0) {
                            LNV_CHECK(once == 0 || !lnv_node_is_null(lt_find_(&e, "c/when")) || !lnv_node_is_null(lt_find_(&e, "c/also")));
                        } else {
                            /* A Repeat hears of a new count twice: the first time can have been enough. */
                            const bool made = lnv_node_child_count(e.ui, lt_find_(&e, "c/rows")) == 4u;
                            LNV_CHECK(lt_rows_are_(&e, made ? "ABCD" : "AB"));
                        }
                        if (how == SECOND_UPDATE) {     /* still none: it is not told again */
                            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
                            e.t += 16 * LNV_NS_PER_MS;
                            fi.width = 400.0f;
                            fi.height = 300.0f;
                            fi.content_scale = 1.0f;
                            fi.time_ns = e.t;
                            LNV_CHECK_OK(lnv_ui_begin_frame(e.ui, &fi));
                            lt_fail_(&e, false, 0);
                            (void)lnv_ui_update(e.ui);
                            lt_fail_(&e, false, -1);
                            LNV_CHECK_EQ_INT(e.err.count, told);
                            LNV_CHECK(once == 1 || lnv_ui_needs_frame(e.ui, &when));
                        }
                    }
                    if (how != NEVER) {
                        lt_pump_(&e);
                        if (kind == 0) {
                            LNV_CHECK(lt_text_is_(&e, "c/when/t", LNV_PROP_TEXT, "A"));
                            LNV_CHECK(lt_text_is_(&e, "c/also", LNV_PROP_TEXT, "also"));
                        } else {
                            LNV_CHECK(lt_rows_are_(&e, "ABCD"));
                        }
                        LNV_CHECK_EQ_INT(e.err.count, told);
                        lt_pump_(&e);
                        LNV_CHECK(!lnv_ui_needs_frame(e.ui, &when));
                        if (told > 0) {     /* the next time it is told again */
                            lt_set_(&e, "show", lt_bool_(false));
                            lt_set_(&e, "rows.count", lt_int_(0));
                            (void)lt_set_without_memory_(&e, "show", lt_bool_(true), false, 0);
                            (void)lt_set_without_memory_(&e, "rows.count", lt_int_(3), false, 0);
                            LNV_CHECK_EQ_INT(e.err.count, told + 3);
                            lt_pump_(&e);
                            LNV_CHECK(lt_rows_are_(&e, "ABC") && lt_text_is_(&e, "c/when/t", LNV_PROP_TEXT, "A"));
                        }
                    }
                    lt_done_(&e);
                    if (lnv_test_current_failed()) {
                        printf("  kind %d, once %d, how %d, allocation %d\n", kind, once, how, (int)at);
                        return;
                    }
                }
                LNV_CHECK(done && failed > 3);
            }
        }
    }
}

/* What waits for memory goes with the part of the layout that it is in; and a model that has no memory for an answer has not
 * said that there is nothing. */
static void test_lt_structure_waits(void)
{
    static const char *const no_memory[] = {"rows.count", "rows[1].id"};
    static const char twice[] = "--! lnvl 1\n{ Column; id = \"c\"; { Text; id = \"t\"; when = bind \"fmt('{0}{0}', other) ~= 'O'\"; text = \"x\"; }; }\n";
    static const char two[] = "--! lnvl 1\n{ Column; id = \"c\"; { ScrollView; id = \"rows\"; { Repeat; items = bind \"rows\"; key = \"id\";"
                              " { Text; text = bind \"item.name\"; }; }; }; }\n"; /* but a ScrollView has one child at most */
    static char longer[700];
    LtEnv_ e;
    size_t i;
    int64_t at;
    bool made = false;
    LNV_REQUIRE(lt_structure_open_(&e, true));
    (void)lt_set_without_memory_(&e, "plain", lt_bool_(true), false, 0);
    LNV_CHECK_EQ_INT(e.err.count, 1);
    (void)lt_set_without_memory_(&e, "show", lt_bool_(false), false, 0);    /* and with it goes the one that waits */
    LNV_CHECK_EQ_INT(e.err.count, 1);
    LNV_CHECK(lnv_node_is_null(lt_find_(&e, "c/when")));
    lt_pump_(&e);
    LNV_CHECK(lnv_node_is_null(lt_find_(&e, "c/when")));

    /* Two wait, and there is no memory for the first one again: the second one is made. */
    (void)lt_set_without_memory_(&e, "show", lt_bool_(true), false, 0);
    LNV_CHECK_EQ_INT(e.err.count, 3);
    LNV_CHECK(lnv_node_is_null(lt_find_(&e, "c/when")) && lnv_node_is_null(lt_find_(&e, "c/also")));
    e.model.arm = &e;
    e.model.arm_once = true;
    e.model.arm_at = 0;
    lt_pump_(&e);
    LNV_CHECK(e.model.arm == NULL && lt_once_at_ < 0);
    LNV_CHECK(lnv_node_is_null(lt_find_(&e, "c/when")) != lnv_node_is_null(lt_find_(&e, "c/also")));
    lt_pump_(&e);
    LNV_CHECK_EQ_INT(e.err.count, 3);
    LNV_CHECK(lt_text_is_(&e, "c/also", LNV_PROP_TEXT, "also"));
    LNV_CHECK(lt_text_is_(&e, "c/when/inner", LNV_PROP_TEXT, "inner"));
    for (i = 0u; i < 2u; ++i) {
        const int told = e.err.count;
        const LnvNode first = lnv_node_first_child(e.ui, lt_find_(&e, "c/rows"));
        const LnvNode second = lnv_node_next_sibling(e.ui, first);
        lt_set_(&e, "rows.count", lt_int_(2));
        e.model.no_memory_for = no_memory[i];
        lt_set_(&e, "rows.count", lt_int_(3));
        e.model.no_memory_for = NULL;
        LNV_CHECK_EQ_INT(e.err.count, told + 1);
        LNV_CHECK_EQ_INT(e.err.error, LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK(lt_rows_are_(&e, "AB"));
        lt_pump_(&e);
        LNV_CHECK(lt_rows_are_(&e, "ABC"));
        LNV_CHECK_EQ_U64(lnv_node_first_child(e.ui, lt_find_(&e, "c/rows")).id, first.id);
        LNV_CHECK_EQ_U64(lnv_node_next_sibling(e.ui, first).id, second.id);
    }
    lt_done_(&e);
    for (i = 0u; i < 2u; ++i) {
        LNV_REQUIRE(lt_init_(&e));
        lt_main_model_(&e);
        LNV_REQUIRE(lt_load_(&e, lt_structure_src_) == LNV_OK);
        e.model.no_memory_for = no_memory[i];
        LNV_CHECK_EQ_INT(lt_make_(&e, true), LNV_ERR_OUT_OF_MEMORY);
        e.model.no_memory_for = NULL;
        LNV_CHECK_OK(lt_make_(&e, true));
        LNV_CHECK(lt_rows_are_(&e, "AB"));
        lt_done_(&e);
    }

    /* Another error is not tried again, and it is told every time: a Repeat hears of a new count twice. */
    LNV_REQUIRE(lt_init_(&e));
    lt_main_model_(&e);
    lt_set_(&e, "rows.count", lt_int_(1));
    LNV_REQUIRE(lt_load_(&e, two) == LNV_OK);
    LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
    lt_pump_(&e);
    lt_pump_(&e);
    for (i = 1u; i < 3u; ++i) {
        int64_t when;
        lt_set_(&e, "rows.count", lt_int_(2));
        LNV_CHECK_EQ_INT(e.err.count, 2 * (int)i);
        LNV_CHECK_EQ_INT(e.err.error, LNV_ERR_INVALID_ARGUMENT);
        lt_pump_(&e);
        lt_pump_(&e);
        LNV_CHECK_EQ_INT(e.err.count, 2 * (int)i);
        LNV_CHECK(!lnv_ui_needs_frame(e.ui, &when) && lt_rows_are_(&e, "A"));
        lt_set_(&e, "rows.count", lt_int_(1));
    }
    lt_done_(&e);

    for (at = 0; at < 2000 && !made; ++at) {
        LnvResult r;
        LNV_REQUIRE(lt_init_(&e));
        lt_main_model_(&e);
        memset(longer, 'z', sizeof(longer) - 1u);
        lt_set_(&e, "other", lt_str_(longer));
        LNV_REQUIRE(lt_load_(&e, twice) == LNV_OK);
        lt_fail_(&e, true, at);
        r = lt_make_(&e, true);
        made = lt_once_at_ >= 0;
        lt_fail_(&e, true, -1);
        LNV_CHECK_EQ_INT(r, made ? LNV_OK : LNV_ERR_OUT_OF_MEMORY);
        if (r == LNV_OK) LNV_CHECK(lt_text_is_(&e, "c/t", LNV_PROP_TEXT, "x"));
        lt_done_(&e);
        if (lnv_test_current_failed()) {
            printf("  allocation %d\n", (int)at);
            return;
        }
    }
    LNV_CHECK(made && at > 5);
}

/* A great many of them wait: each is tried once in an update, not again with every change of the model, and all of them are
 * there as soon as there is memory (KI-397). */
static void test_lt_many_wait_for_memory(void)
{
    static const char src[] = "--! lnvl 1\n{ Column; id = \"c\"; { Column; id = \"rows\"; { Repeat; items = bind \"many\";"
                              " { Column; { Text; text = \"x\"; when = bind \"plain\"; }; { Text; text = \"y\"; when = bind \"plain\"; }; }; }; };"
                              " { Text; id = \"t\"; text = bind \"other\"; }; }\n";
    enum { ROWS = 2100 }; /* so that they are more than the limit of a round */
    LtEnv_ e;
    LnvNode row;
    int64_t when;
    int n = 0, k;
    LNV_REQUIRE(lt_init_(&e));
    lt_set_(&e, "plain", lt_bool_(false));
    lt_set_(&e, "other", lt_str_("O"));
    lt_set_(&e, "many.count", lt_int_(ROWS));
    LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
    LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
    lt_pump_(&e);
    lt_pump_(&e);
    e.model.no_memory_for = "plain";
    e.model.gets_plain = 0;
    lt_set_(&e, "plain", lt_bool_(true));
    LNV_CHECK_EQ_INT(e.model.gets_plain, 2 * ROWS);
    for (k = 0; k < 5; ++k) lt_set_(&e, "other", lt_str_(k % 2 == 0 ? "P" : "Q"));
    LNV_CHECK_EQ_INT(e.model.gets_plain, 2 * ROWS);
    lt_pump_(&e);
    LNV_CHECK_EQ_INT(e.model.gets_plain, 4 * ROWS);
    LNV_CHECK_EQ_INT(e.err.count, 2 * ROWS);
    LNV_CHECK(lnv_ui_needs_frame(e.ui, &when));
    e.model.no_memory_for = NULL;
    lt_pump_(&e);
    lt_pump_(&e);
    for (row = lnv_node_first_child(e.ui, lt_find_(&e, "c/rows")); row.id != 0u; row = lnv_node_next_sibling(e.ui, row)) {
        n += (int)lnv_node_child_count(e.ui, row);
    }
    LNV_CHECK_EQ_INT(n, 2 * ROWS);
    LNV_CHECK(!lnv_ui_needs_frame(e.ui, &when));
    lt_done_(&e);
}

/* A component of which only some of the arrays for the parameters could be allocated. */
static void test_lt_component_out_of_memory(void)
{
    static const char src[] = "--! lnvl 1\n{ Column; id = \"c\"; uses = { \"res://lib.lnvl\" };\n"
                              "  { Wrap; id = \"w\"; title = tr(\"title\"); }; }\n";
    int64_t at;
    int once;
    for (once = 0; once < 2; ++once) {
        bool made = false;
        for (at = 0; at < 2000 && !made; ++at) {
            LtEnv_ e;
            LnvResult r;
            LNV_REQUIRE(lt_init_(&e));
            lt_tr_on_(&e);
            LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
            lt_fail_(&e, once == 1, at);
            r = lt_make_(&e, true);
            lt_fail_(&e, once == 1, -1);
            made = r == LNV_OK;
            if (!made) {
                LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                LNV_CHECK(e.inst == NULL);
            }
            lt_done_(&e);
        }
        LNV_CHECK(made && at > 10);
    }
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

/* ==== The model is changed where the UI only reads (KI-2014) ================================= */

typedef struct LtRows_ {
    LnvListModel base; /* first */
    LtEnv_ *e;
    int what;          /* in the next call: 1, 2 = the store says so; 3 = the instance is destroyed; 4 = another model, a patch */
    LnvNode toasts;
    LnvResult toast, model, patch;
} LtRows_;

static uint32_t lt_rows_count_(const LnvListModel *m)
{
    LNV_UNUSED(m);
    return 3u;
}

static LnvResult lt_rows_format_(void *user, const LnvListModel *m, uint32_t index, LnvStrBuf *out)
{
    LtRows_ *r = (LtRows_ *)user;
    const int what = r->what;
    LNV_UNUSED(m);
    r->what = 0;
    if (what == 1 || what == 2) {
        LnvValue v;
        LnvToastDesc td = lnv_toast_desc_default();
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_BOOL;
        v.u.b = what == 1;
        lt_set_(r->e, "loaded", v);
        v.u.b = what != 1;
        lt_set_(r->e, "loading", v);
        lt_set_(r->e, "rows.count", lt_int_(what == 1 ? 3 : 1));
        td.message_utf8 = "loaded";
        r->toast = lnv_toast_host_push(r->e->ui, r->toasts, &td, NULL);
    } else if (what == 3) {
        lnv_layout_instance_destroy(r->e->inst);
        r->e->inst = NULL;
    } else if (what == 4) {
        r->model = lnv_layout_instance_set_model(r->e->inst, NULL);
        r->patch = lnv_layout_apply_patch(r->e->inst, r->e->doc, NULL);
    }
    return lnv_strbuf_appendf(out, "row %u", (unsigned)index);
}

/* The texts of what is in the column after the box and the toasts. */
static void lt_rows_check_(LtEnv_ *e, const char *want)
{
    char got[64];
    size_t at = 0u;
    LnvNode k = lnv_node_first_child(e->ui, lt_find_(e, "c"));
    got[0] = '\0';
    k = lnv_node_next_sibling(e->ui, lnv_node_next_sibling(e->ui, k));
    for (; k.id != 0u && at + 8u < sizeof(got); k = lnv_node_next_sibling(e->ui, k)) {
        at += (size_t)snprintf(got + at, sizeof(got) - at, "%.6s ", lnv_node_get_string(e->ui, k, LNV_PROP_TEXT, NULL));
    }
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, __LINE__, "\"%s\", not \"%s\"", got, want);
}

static void test_lt_changed_in_a_formatter(void)
{
    static const char k_src[] = "--! lnvl 1\n{ Column; id = \"c\"; { ComboBox; id = \"box\"; }; { Toast; id = \"toasts\"; };"
                                " { Text; text = \"yes\"; when = bind \"loaded\"; }; { Text; text = \"wait\"; when = bind \"loading\"; };"
                                " { Repeat; items = bind \"rows\"; { Text; text = \"r\"; }; }; }\n";
    static const LnvListModelVtbl vt = {(uint32_t)sizeof(LnvListModelVtbl), lt_rows_count_, NULL, NULL, NULL, NULL, NULL};
    LtEnv_ e;
    LtRows_ r;
    LnvNode box, column;
    LnvValue v;
    int64_t when;
    int end;
    LNV_REQUIRE(lt_init_(&e));
    memset(&r, 0, sizeof(r));
    r.base.vtbl = &vt;
    r.e = &e;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BOOL;
    lt_set_(&e, "loaded", v);
    v.u.b = true;
    lt_set_(&e, "loading", v);
    lt_set_(&e, "rows.count", lt_int_(1));
    LNV_REQUIRE(lt_load_(&e, k_src) == LNV_OK);
    LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
    lt_pump_(&e);
    column = lt_find_(&e, "c");
    box = lt_find_(&e, "c/box");
    r.toasts = lt_find_(&e, "c/toasts");
    LNV_CHECK_OK(lnv_combo_box_set_model(e.ui, box, &r.base, lt_rows_format_, &r));
    lt_rows_check_(&e, "wait r ");
    r.what = 1;
    LNV_CHECK_OK(lnv_node_set_int(e.ui, box, LNV_PROP_SELECTED_INDEX, 1));
    LNV_CHECK_EQ_INT(r.what, 0);
    LNV_CHECK_EQ_INT(r.toast, LNV_ERR_PRECONDITION); /* or it is there */
    LNV_CHECK(lnv_ui_needs_frame(e.ui, &when));
    lt_pump_(&e);
    lt_rows_check_(&e, "yes r r r ");
    r.what = 2;
    LNV_CHECK_OK(lnv_node_set_int(e.ui, box, LNV_PROP_SELECTED_INDEX, 2));
    lt_pump_(&e);
    lt_rows_check_(&e, "wait r ");
    r.what = 4;                                      /* refused before anything has changed */
    LNV_CHECK_OK(lnv_node_set_int(e.ui, box, LNV_PROP_SELECTED_INDEX, 1));
    LNV_CHECK_EQ_INT(r.model, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(r.patch, LNV_ERR_PRECONDITION);
    lt_pump_(&e);
    lt_rows_check_(&e, "wait r ");
    lt_set_(&e, "rows.count", lt_int_(2));
    v.u.b = false;
    lt_set_(&e, "loading", v);
    lt_pump_(&e);
    lt_rows_check_(&e, "r r ");
    r.what = 3;
    LNV_CHECK_OK(lnv_node_set_int(e.ui, box, LNV_PROP_SELECTED_INDEX, 0));
    lt_pump_(&e);
    LNV_CHECK(!lnv_node_is_valid(e.ui, column));
    lt_done_(&e);
    for (end = 0; end < 2; ++end) { /* the instance is gone before the update that would do the rest; there is none any more */
        LNV_REQUIRE(lt_init_(&e));
        LNV_REQUIRE(lt_load_(&e, k_src) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        lt_pump_(&e);
        column = lt_find_(&e, "c");
        box = lt_find_(&e, "c/box");
        r.toasts = lt_find_(&e, "c/toasts");
        LNV_CHECK_OK(lnv_combo_box_set_model(e.ui, box, &r.base, lt_rows_format_, &r));
        r.what = end == 0 ? 1 : 3;
        LNV_CHECK_OK(lnv_node_set_int(e.ui, box, LNV_PROP_SELECTED_INDEX, 1));
        LNV_CHECK_EQ_INT(r.what, 0);
        if (end == 0) {
            lnv_layout_instance_destroy(e.inst);
            e.inst = NULL;
            lt_pump_(&e);
            LNV_CHECK(!lnv_node_is_valid(e.ui, column));
        }
        lt_done_(&e);
    }
    {                               /* what was refused has not taken a binding away */
        LNV_REQUIRE(lt_init_(&e));
        lt_set_(&e, "msg", lt_str_("a"));
        LNV_REQUIRE(lt_load_(&e, "--! lnvl 1\n{ Column; id = \"c\"; { Text; id = \"m\"; text = bind \"fmt('<{0}>', msg)\"; };"
                                 " { ComboBox; id = \"box\"; }; }\n") == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        lt_pump_(&e);
        box = lt_find_(&e, "c/box");
        LNV_CHECK_OK(lnv_combo_box_set_model(e.ui, box, &r.base, lt_rows_format_, &r));
        r.what = 4;
        LNV_CHECK_OK(lnv_node_set_int(e.ui, box, LNV_PROP_SELECTED_INDEX, 1));
        LNV_CHECK_EQ_INT(r.patch, LNV_ERR_PRECONDITION);
        lt_set_(&e, "msg", lt_str_("b"));
        lt_pump_(&e);
        LNV_CHECK(lt_text_is_(&e, "c/m", LNV_PROP_TEXT, "<b>"));
        lt_done_(&e);
    }
}

static void lt_one_goes_(LtEnv_ *e)
{
    if (e->goes == NULL) return;
    lnv_layout_instance_destroy(*e->goes);
    *e->goes = NULL;
    e->goes = NULL;
}

/* Two instances wait for the next update, and while one of them has its turn, the application destroys the other one, or
 * the one whose turn it is. */
static void test_lt_one_of_two_goes(void)
{
    static const char k_src[] = "--! lnvl 1\n{ Column; id = \"c\"; { ComboBox; id = \"box\"; }; { Toast; id = \"toasts\"; };"
                                " { Text; text = tr(\"yes\"); when = bind \"loaded\"; }; }\n";
    static const LnvListModelVtbl vt = {(uint32_t)sizeof(LnvListModelVtbl), lt_rows_count_, NULL, NULL, NULL, NULL, NULL};
    int k;
    for (k = 0; k < 2; ++k) {
        LtEnv_ e;
        LtRows_ r;
        LnvLayoutInstance *two[2];
        LnvNode root[2], box;
        memset(&r, 0, sizeof(r));
        r.base.vtbl = &vt;
        r.e = &e;
        LNV_REQUIRE(lt_init_(&e));
        e.hooks.resolve_tr = lt_resolve_tr_;
        e.hooks.user = &e;
        LNV_REQUIRE(lt_load_(&e, k_src) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        two[0] = e.inst;
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        two[1] = e.inst;
        e.inst = NULL;
        lt_pump_(&e);
        root[0] = lnv_layout_instance_root(two[0]);
        root[1] = lnv_layout_instance_root(two[1]);
        box = lnv_node_first_child(e.ui, root[0]);
        r.toasts = lnv_node_next_sibling(e.ui, box);
        LNV_CHECK_OK(lnv_combo_box_set_model(e.ui, box, &r.base, lt_rows_format_, &r));
        r.what = 1;
        LNV_CHECK_OK(lnv_node_set_int(e.ui, box, LNV_PROP_SELECTED_INDEX, 1));
        LNV_CHECK_EQ_INT(r.what, 0);
        e.goes = &two[k];
        e.in_callback = lt_one_goes_;
        lt_pump_(&e);
        e.in_callback = NULL;
        LNV_CHECK(e.goes == NULL); /* it was asked for the text */
        LNV_CHECK(!lnv_node_is_valid(e.ui, root[k]));
        LNV_CHECK(lnv_node_is_valid(e.ui, root[1 - k]));
        LNV_CHECK_EQ_U64(lnv_node_child_count(e.ui, root[1 - k]), 3u);
        lt_pump_(&e);
        lnv_layout_instance_destroy(two[1 - k]);
        lt_done_(&e);
    }
}

static void lt_pointer_(LtEnv_ *e, LnvEventType type, LnvVec2 at)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    e->t += 1000000LL;
    ev.timestamp_ns = e->t;
    ev.type = type;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.x = at.x;
    ev.u.pointer.y = at.y;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    LNV_CHECK_OK(lnv_ui_push_event(e->ui, &ev));
    lt_pump_(e);
}

/* Text is dragged from a field that writes `doc` to another control of the layout. Whatever that shows, "two " is not gone afterwards. */
static void test_lt_drag_text(void)
{
    static const struct {
        const char *text, *first, *second, *doc;
    } cases[] = {
        { "{ \"doc\", mode = \"twoway\" }", "two one three", "two one three", "two one three" },
        { "\"doc\"", "one two three", "one two three", "one two three" },             /* it shows the document again, and only that */
        { "\"upper(doc)\"", "one two three", "ONE TWO THREE", "one two three" },
        { "\"fmt('{0}!', doc)\"", "one two three", "one two three!", "one two three" },
        { "{ \"other\", mode = \"twoway\" }", "one three", "two x", "one three" },
        { "\"other\"", "one three", "two x", "one three" },
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        LtEnv_ e;
        LnvNode a, b;
        LnvRect ra, rb;
        LnvValue v;
        char src[512];
        int k;
        LNV_REQUIRE(lt_init_(&e));
        LNV_CHECK_OK(lnv_ui_enable_drag_drop(e.ui, NULL));
        lt_set_(&e, "doc", lt_str_("one two three"));
        lt_set_(&e, "other", lt_str_("x"));
        (void)snprintf(src, sizeof(src),
                       "--! lnvl 1\n{ Column; id = \"c\";\n"
                       "  { TextField; id = \"a\"; width = 300; height = 40; text = bind { \"doc\", mode = \"twoway\" }; };\n"
                       "  { TextField; id = \"b\"; width = 300; height = 40; text = bind %s; };\n}\n",
                       cases[i].text);
        LNV_REQUIRE(lt_load_(&e, src) == LNV_OK);
        LNV_REQUIRE(lt_make_(&e, true) == LNV_OK);
        lt_pump_(&e);
        a = lt_find_(&e, "c/a");
        b = lt_find_(&e, "c/b");
        LNV_CHECK_OK(lnv_node_focus(e.ui, a, LNV_FOCUS_PROGRAM));
        lt_key_(&e, LNV_KEY_HOME, 0u);
        for (k = 0; k < 8; ++k) lt_key_(&e, LNV_KEY_RIGHT, k < 4 ? 0u : LNV_MOD_SHIFT);
        ra = lnv_node_window_bounds(e.ui, a);
        rb = lnv_node_window_bounds(e.ui, b);
        /* Without a font every character is 0.55 em wide. */
        lt_pointer_(&e, LNV_EVENT_POINTER_DOWN, lnv_vec2(ra.x + 13.0f + 5.5f * 7.7f, ra.y + 14.0f));
        lt_pointer_(&e, LNV_EVENT_POINTER_MOVE, lnv_vec2(ra.x + 13.0f + 7.5f * 7.7f, ra.y + 14.0f));
        lt_pointer_(&e, LNV_EVENT_POINTER_MOVE, lnv_vec2(rb.x + 13.0f, rb.y + 14.0f));
        lt_pointer_(&e, LNV_EVENT_POINTER_UP, lnv_vec2(rb.x + 13.0f, rb.y + 14.0f));
        lt_pump_(&e);
        LNV_CHECK(lt_text_is_(&e, "c/a", LNV_PROP_TEXT, cases[i].first));
        LNV_CHECK(lt_text_is_(&e, "c/b", LNV_PROP_TEXT, cases[i].second));
        LNV_CHECK_OK(lnv_store_get(e.store, "doc", &v));
        LNV_CHECK(v.u.str.len == strlen(cases[i].doc) && memcmp(v.u.str.ptr, cases[i].doc, v.u.str.len) == 0);
        lt_done_(&e);
    }
}

LNV_TEST_SUITE(layout_text) = {
    {"layout.runtime.drag_text", test_lt_drag_text},
    {"layout.runtime.changed_in_a_formatter", test_lt_changed_in_a_formatter},
    {"layout.runtime.one_of_two_goes", test_lt_one_of_two_goes},
    {"layout.runtime.font_features_from_binding", test_lt_font_features_from_binding},
    {"layout.runtime.dates_from_binding", test_lt_dates_from_binding},
    {"layout.runtime.date_time_picker", test_lt_date_time_picker},
    {"layout.runtime.color_and_font", test_lt_color_and_font},
    {"layout.runtime.retranslate", test_lt_retranslate},
    {"layout.runtime.retranslate_components", test_lt_retranslate_components},
    {"layout.runtime.retranslate_keeps_user_state", test_lt_retranslate_keeps_user_state},
    {"layout.runtime.retranslate_keeps_selection", test_lt_retranslate_keeps_selection},
    {"layout.runtime.retranslate_max_length", test_lt_retranslate_max_length},
    {"layout.runtime.retranslate_wrong_features", test_lt_retranslate_wrong_features},
    {"layout.runtime.retranslate_keeps_changed_properties", test_lt_retranslate_keeps_changed_properties},
    {"layout.runtime.retranslate_failures", test_lt_retranslate_failures},
    {"layout.runtime.retranslate_out_of_memory", test_lt_retranslate_out_of_memory},
    {"layout.runtime.retranslate_fallback_out_of_memory", test_lt_retranslate_fallback_out_of_memory},
    {"layout.runtime.retranslate_keeps_typed_text", test_lt_retranslate_keeps_typed_text},
    {"layout.runtime.wrong_text_at_first", test_lt_wrong_text_at_first},
    {"layout.runtime.fallback_out_of_memory_at_first", test_lt_fallback_out_of_memory_at_first},
    {"layout.runtime.many_wait_for_memory", test_lt_many_wait_for_memory},
    {"layout.runtime.component_out_of_memory", test_lt_component_out_of_memory},
    {"layout.runtime.component_id_and_condition", test_lt_component_id_and_condition},
    {"layout.runtime.bindings_out_of_memory", test_lt_bindings_out_of_memory},
    {"layout.runtime.structure_out_of_memory", test_lt_structure_out_of_memory},
    {"layout.runtime.structure_waits", test_lt_structure_waits},
    {"layout.runtime.combo_box_before_its_items", test_lt_combo_box_before_its_items},
    {"layout.runtime.retranslate_after_patch", test_lt_retranslate_after_patch},
    {"layout.runtime.retranslate_with_changes_waiting", test_lt_retranslate_with_changes_waiting},
    {"layout.runtime.retranslate_during_layout", test_lt_retranslate_during_layout},
    {"layout.runtime.retranslate_condition_out_of_memory", test_lt_retranslate_condition_out_of_memory},
    {"layout.runtime.retranslate_does_not_grow", test_lt_retranslate_does_not_grow},
    {"layout.runtime.retranslate_reentry", test_lt_retranslate_reentry},
};
LNV_TEST_SUITE_COUNT(layout_text);
