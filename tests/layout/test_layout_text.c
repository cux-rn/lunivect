/*
 * What RFC-0038 adds to layouts: fontFeatures from a binding, and lnv_layout_instance_retranslate (T5-OPUS-N).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "test_font_features_cases.h"
#include "lunivect/layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct LtErr_ {
    int count;
    LnvPropId prop;
    LnvResult error;
    char message[160];
} LtErr_;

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
    return lnv_ui_register_builtin_widgets(e->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED |
                                                      LNV_WIDGETS_PRO) == LNV_OK;
}

static LnvResult lt_load_(LtEnv_ *e, const char *src)
{
    LnvLayoutDiagList *diags = NULL;
    LnvResult r = lnv_layout_load_text(e->ctx, src, strlen(src), NULL, &e->doc, &diags);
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

static LnvResult lt_make_(LtEnv_ *e, bool with_model)
{
    LnvLayoutInstantiateDesc id = lnv_layout_instantiate_desc_default();
    id.model = with_model ? lnv_store_model(e->store) : NULL;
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

LNV_TEST_SUITE(layout_text) = {
    {"layout.runtime.font_features_from_binding", test_lt_font_features_from_binding},
};
LNV_TEST_SUITE_COUNT(layout_text);
