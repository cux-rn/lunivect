/*
 * Lunivect Inspect unit tests (T5-DEV-01, RFC-0026 §8.0).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core/files.h"
#include "lunivect/core/json.h"
#include "lunivect/inspect.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_machine.h"
#include "lunivect/ui_pickers.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"
#include "lunivect/ui_workbench.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct InspFixture {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvTextEngine *te;
    LnvUi *ui;
} InspFixture;

static bool insp_init_(InspFixture *f, uint32_t groups)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvTextEngineDesc td;
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(f, 0, sizeof(*f));
    if (lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator()) != LNV_OK) return false;
    cd.allocator = &f->tracker.iface;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    if (lnv_text_engine_create(f->ctx, &td, &f->te) != LNV_OK) return false;
    ud.text = f->te;
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) return false;
    if (groups != 0u && lnv_ui_register_builtin_widgets(f->ui, groups) != LNV_OK) return false;
    return true;
}

static void insp_fini_(InspFixture *f)
{
    LnvAllocStats st;
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    if (f->te != NULL) lnv_text_engine_destroy(f->te);
    if (f->ctx != NULL) lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->tracker);
}

static void insp_layout_(InspFixture *f, float w, float h)
{
    LnvUiFrameInfo fi;
    memset(&fi, 0, sizeof(fi));
    fi.size = (uint32_t)sizeof(fi);
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void insp_set_wh_(LnvUi *ui, LnvNode n, float w, float h)
{
    LnvValue vw = lnv_value_length(lnv_length_dp(w));
    LnvValue vh = lnv_value_length(lnv_length_dp(h));
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_WIDTH, &vw));
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_HEIGHT, &vh));
}

/* ---- 1. Preconditions, args, viewports, popups & subtree root ------------------------------- */

static void test_inspect_preconditions_and_args(void)
{
    InspFixture f;
    LnvStrBuf sb;
    LnvInspectSnapshotOpts opts;
    LnvNode none, col, btn, pop, det;
    none.id = 0u;

    LNV_REQUIRE(insp_init_(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    lnv_strbuf_init(&sb, lnv_context_allocator(f.ctx));

    /* NULL args */
    LNV_CHECK_EQ_INT(lnv_inspect_snapshot(NULL, LNV_VIEWPORT_MAIN, none, NULL, &sb), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);

    /* Bad opts->size and unknown flags */
    opts = lnv_inspect_snapshot_opts_default();
    opts.size = 4u;
    LNV_CHECK_EQ_INT(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, &opts, &sb), LNV_ERR_INVALID_ARGUMENT);
    opts = lnv_inspect_snapshot_opts_default();
    opts.flags = 0x8000u;
    LNV_CHECK_EQ_INT(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, &opts, &sb), LNV_ERR_INVALID_ARGUMENT);

    /* Unknown viewport */
    LNV_CHECK_EQ_INT(lnv_inspect_snapshot(f.ui, 999ull, none, NULL, &sb), LNV_ERR_NOT_FOUND);

    /* Before first layout -> PRECONDITION */
    LNV_CHECK_EQ_INT(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, NULL, &sb), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_U64(sb.len, 0u);

    /* Build tree + open popup + detached node */
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_name(f.ui, col, "main_col") == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_name(f.ui, btn, "ok_btn") == LNV_OK);
    LNV_REQUIRE(lnv_node_set_string(f.ui, btn, LNV_PROP_TEXT, "OK") == LNV_OK);
    insp_set_wh_(f.ui, btn, 80.0f, 28.0f);
    LNV_REQUIRE(lnv_node_append(f.ui, col, btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), col) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pop) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_name(f.ui, pop, "my_popup") == LNV_OK);
    insp_set_wh_(f.ui, pop, 120.0f, 60.0f);
    {
        LnvPopupDesc pd;
        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.content = pop;
        pd.placement = LNV_POPUP_CENTER;
        LNV_REQUIRE(lnv_ui_open_popup(f.ui, &pd) == LNV_OK);
    }

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &det) == LNV_OK);
    insp_layout_(&f, 400.0f, 300.0f);

    /* Detached node has not been arranged -> PRECONDITION */
    LNV_CHECK_EQ_INT(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, det, NULL, &sb), LNV_ERR_PRECONDITION);

    /* Stale node -> STALE_HANDLE */
    lnv_node_destroy(f.ui, det);
    LNV_CHECK_EQ_INT(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, det, NULL, &sb), LNV_ERR_STALE_HANDLE);

    /* Whole viewport includes Root, main_col, ok_btn, AND open popup */
    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, NULL, &sb));
    LNV_CHECK(sb.len > 0u);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "Column #main_col") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "Button #ok_btn \"OK\"") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "Panel #my_popup") != NULL);

    /* Subtree root excludes popup and siblings */
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, btn, NULL, &sb));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "Button #ok_btn \"OK\"") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "main_col") == NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "my_popup") == NULL);

    lnv_strbuf_destroy(&sb);
    insp_fini_(&f);
}

/* ---- 2. Text format, JSON escaping, 80-grapheme truncation & hidden flag -------------------- */

static void test_inspect_text_format_and_truncation(void)
{
    InspFixture f;
    LnvStrBuf sb;
    LnvInspectSnapshotOpts opts;
    LnvNode col, btn, tf, hid, long_txt, none;
    char long_str[300];
    size_t i;
    none.id = 0u;

    LNV_REQUIRE(insp_init_(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    lnv_strbuf_init(&sb, lnv_context_allocator(f.ctx));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_name(f.ui, col, "root_col") == LNV_OK);
    insp_set_wh_(f.ui, col, 320.0f, 200.0f);

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_name(f.ui, btn, "esc_btn") == LNV_OK);
    LNV_REQUIRE(lnv_node_set_string(f.ui, btn, LNV_PROP_TEXT, "A\"B\\C\nD\tE") == LNV_OK);
    insp_set_wh_(f.ui, btn, 80.5f, 28.0f);

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_name(f.ui, tf, "name_tf") == LNV_OK);
    LNV_REQUIRE(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "Lunivect") == LNV_OK);
    insp_set_wh_(f.ui, tf, 150.0f, 28.0f);

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT, &hid) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_name(f.ui, hid, "secret_hidden") == LNV_OK);
    LNV_REQUIRE(lnv_node_set_string(f.ui, hid, LNV_PROP_TEXT, "HiddenText") == LNV_OK);
    LNV_REQUIRE(lnv_node_set_enum(f.ui, hid, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_HIDDEN) == LNV_OK);

    /* 90 grapheme clusters: 80 kept + UTF-8 ellipsis U+2026 */
    for (i = 0u; i < 90u; ++i) long_str[i] = (char)('a' + (i % 26u));
    long_str[90] = '\0';
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT, &long_txt) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_name(f.ui, long_txt, "long_txt") == LNV_OK);
    LNV_REQUIRE(lnv_node_set_string(f.ui, long_txt, LNV_PROP_TEXT, long_str) == LNV_OK);

    LNV_REQUIRE(lnv_node_append(f.ui, col, btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, col, tf) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, col, hid) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, col, long_txt) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_focus(f.ui, btn, LNV_FOCUS_PROGRAM));

    insp_layout_(&f, 400.0f, 300.0f);

    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, NULL, &sb));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "Button #esc_btn \"A\\\"B\\\\C\\nD\\tE\"") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "focused") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "TextField #name_tf = \"Lunivect\"") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "secret_hidden") == NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), long_str) == NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "\xE2\x80\xA6\"") != NULL);

    /* With LNV_INSPECT_SNAP_HIDDEN, hidden node appears */
    lnv_strbuf_clear(&sb);
    opts = lnv_inspect_snapshot_opts_default();
    opts.flags |= LNV_INSPECT_SNAP_HIDDEN;
    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, &opts, &sb));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "Text #secret_hidden \"HiddenText\"") != NULL);

    lnv_strbuf_destroy(&sb);
    insp_fini_(&f);
}

/* ---- 3. JSON roundtrip via lnv_json_parse + 3 limits (depth, nodes, bytes) ------------------ */

static void test_inspect_json_and_limits(void)
{
    InspFixture f;
    LnvStrBuf sb;
    LnvInspectSnapshotOpts opts;
    LnvNode cur, leaf, none;
    LnvJsonDoc *doc = NULL;
    const LnvJsonValue *root_v, *kids_v;
    bool tb = false;
    const char *reason = NULL;
    int d;
    none.id = 0u;

    LNV_REQUIRE(insp_init_(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    lnv_strbuf_init(&sb, lnv_context_allocator(f.ctx));

    /* Build a chain of depth 6 */
    cur = lnv_ui_root(f.ui);
    for (d = 0; d < 6; ++d) {
        LnvNode p;
        char nm[16];
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p) == LNV_OK);
        (void)snprintf(nm, sizeof(nm), "lvl_%d", d);
        LNV_REQUIRE(lnv_node_set_name(f.ui, p, nm) == LNV_OK);
        insp_set_wh_(f.ui, p, 100.0f, 40.0f);
        LNV_REQUIRE(lnv_node_append(f.ui, cur, p) == LNV_OK);
        cur = p;
    }
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT, &leaf) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_string(f.ui, leaf, LNV_PROP_TEXT, "deep_leaf") == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, cur, leaf) == LNV_OK);
    insp_layout_(&f, 300.0f, 200.0f);

    /* Full JSON round-trip (pretty) */
    opts = lnv_inspect_snapshot_opts_default();
    opts.flags |= LNV_INSPECT_SNAP_JSON | LNV_INSPECT_SNAP_PROPERTIES;
    opts.pretty = true;
    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, &opts, &sb));
    LNV_REQUIRE(lnv_json_parse(lnv_context_allocator(f.ctx), lnv_strbuf_cstr(&sb), sb.len, NULL, &doc, NULL) == LNV_OK);
    root_v = lnv_json_root(doc);
    LNV_REQUIRE(lnv_json_type(root_v) == LNV_JSON_OBJECT);
    LNV_CHECK(lnv_json_find(root_v, "viewport") != NULL);
    LNV_CHECK_OK(lnv_json_get_bool(lnv_json_find(root_v, "truncated"), &tb));
    LNV_CHECK(!tb);
    LNV_CHECK(lnv_json_find(root_v, "truncate_reason") == NULL);
    kids_v = lnv_json_find(root_v, "children");
    LNV_REQUIRE(lnv_json_type(kids_v) == LNV_JSON_ARRAY && lnv_json_count(kids_v) == 1u);
    lnv_json_doc_destroy(doc);
    doc = NULL;

    /* Limit 1: max_depth -> LNV_OK + valid JSON + truncated=true + truncate_reason="max_depth" */
    lnv_strbuf_clear(&sb);
    opts = lnv_inspect_snapshot_opts_default();
    opts.flags |= LNV_INSPECT_SNAP_JSON;
    opts.max_depth = 2u;
    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, &opts, &sb));
    LNV_REQUIRE(lnv_json_parse(lnv_context_allocator(f.ctx), lnv_strbuf_cstr(&sb), sb.len, NULL, &doc, NULL) == LNV_OK);
    root_v = lnv_json_root(doc);
    LNV_CHECK_OK(lnv_json_get_bool(lnv_json_find(root_v, "truncated"), &tb));
    LNV_CHECK(tb);
    LNV_CHECK_OK(lnv_json_get_cstr(lnv_json_find(root_v, "truncate_reason"), &reason));
    LNV_CHECK(reason != NULL && strcmp(reason, "max_depth") == 0);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "deep_leaf") == NULL);
    lnv_json_doc_destroy(doc);
    doc = NULL;

    /* Limit 2: max_nodes -> LNV_OK + valid JSON + truncated=true + truncate_reason="max_nodes" */
    lnv_strbuf_clear(&sb);
    opts = lnv_inspect_snapshot_opts_default();
    opts.flags |= LNV_INSPECT_SNAP_JSON;
    opts.max_nodes = 3u;
    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, &opts, &sb));
    LNV_REQUIRE(lnv_json_parse(lnv_context_allocator(f.ctx), lnv_strbuf_cstr(&sb), sb.len, NULL, &doc, NULL) == LNV_OK);
    root_v = lnv_json_root(doc);
    LNV_CHECK_OK(lnv_json_get_bool(lnv_json_find(root_v, "truncated"), &tb));
    LNV_CHECK(tb);
    reason = NULL;
    LNV_CHECK_OK(lnv_json_get_cstr(lnv_json_find(root_v, "truncate_reason"), &reason));
    LNV_CHECK(reason != NULL && strcmp(reason, "max_nodes") == 0);
    lnv_json_doc_destroy(doc);
    doc = NULL;

    /* Limit 3: max_bytes -> LNV_ERR_LIMIT_EXCEEDED and existing `out` contents UNCHANGED */
    lnv_strbuf_clear(&sb);
    LNV_REQUIRE(lnv_strbuf_append_cstr(&sb, "KEEP_ME:") == LNV_OK);
    opts = lnv_inspect_snapshot_opts_default();
    opts.flags |= LNV_INSPECT_SNAP_JSON;
    opts.max_bytes = 32u;
    LNV_CHECK_EQ_INT(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, &opts, &sb), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(sb.len, 8u);
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&sb), "KEEP_ME:") == 0);

    /* Also in text mode */
    opts.flags &= ~LNV_INSPECT_SNAP_JSON;
    opts.max_bytes = 16u;
    LNV_CHECK_EQ_INT(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, &opts, &sb), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(sb.len, 8u);
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&sb), "KEEP_ME:") == 0);

    lnv_strbuf_destroy(&sb);
    insp_fini_(&f);
}

/* ---- 4. Password redaction (built-in TextField + custom LNV_SEM_FLAG_IS_PASSWORD + virtual child) */

static uint32_t pwd_custom_vchildren_(const LnvWidgetSelf *self, uint32_t *out_ids, uint32_t max)
{
    LNV_UNUSED(self);
    if (out_ids != NULL && max >= 1u) out_ids[0] = 1u;
    return 1u;
}

static LnvResult pwd_custom_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LNV_UNUSED(self);
    if (sub_id == 0u) {
        io_info->flags |= LNV_SEM_FLAG_IS_PASSWORD;
        io_info->base.role = LNV_ROLE_TEXT_FIELD;
        io_info->base.name = "CUSTOM_PW_NAME_SECRET";
        io_info->base.value_text = "CUSTOM_PW_VAL_SECRET";
        return LNV_OK;
    }
    if (sub_id == 1u) {
        io_info->base.role = LNV_ROLE_TEXT;
        io_info->base.name = "VCHILD_SECRET_112233";
        io_info->base.value_text = "VCHILD_VAL_445566";
        io_info->bounds_dip = lnv_rect(10.0f, 10.0f, 40.0f, 20.0f);
        return LNV_OK;
    }
    return LNV_ERR_NOT_FOUND;
}

static void test_inspect_password_redaction(void)
{
    InspFixture f;
    LnvStore *store = NULL;
    LnvStoreDesc sd;
    LnvStrBuf sb;
    LnvInspectSnapshotOpts opts;
    LnvNode col, tf, custom_pw, none;
    LnvWidgetClassDesc cd;
    LnvWidgetCallbacks cb;
    LnvPropertyDesc pdesc;
    LnvWidgetClassId cid = 0u;
    LnvPropId secret_prop = 0u;
    LnvBindingDesc bd;
    LnvValue sv;
    int mode;
    none.id = 0u;

    LNV_REQUIRE(insp_init_(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    lnv_strbuf_init(&sb, lnv_context_allocator(f.ctx));

    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    LNV_REQUIRE(lnv_store_create(f.ctx, &sd, &store) == LNV_OK);
    sv = lnv_value_string("SENTINEL_PW_987654321", 21u);
    LNV_REQUIRE(lnv_store_set(store, "auth.pass_field", &sv) == LNV_OK);

    /* Custom widget with LNV_SEM_FLAG_IS_PASSWORD, secret custom property, and secret virtual child */
    cb = lnv_widget_callbacks_init();
    cb.semantic_virtual_children = pwd_custom_vchildren_;
    cb.semantic_info = pwd_custom_sem_info_;
    memset(&pdesc, 0, sizeof(pdesc));
    pdesc.name = "vaultBlob";
    pdesc.type = LNV_VALUE_STRING;
    pdesc.flags = LNV_PROP_BINDABLE;
    cd = lnv_widget_class_desc_default();
    cd.name = "VaultInput";
    cd.base = "Control";
    cd.properties = &pdesc;
    cd.property_count = 1u;
    cd.callbacks = &cb;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &cd, &cid) == LNV_OK);
    LNV_REQUIRE(lnv_ui_find_property(f.ui, "vaultBlob", &secret_prop) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT_FIELD, &tf) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_name(f.ui, tf, "pw_tf") == LNV_OK);
    LNV_REQUIRE(lnv_node_set_bool(f.ui, tf, LNV_PROP_PASSWORD, true) == LNV_OK);
    insp_set_wh_(f.ui, tf, 180.0f, 28.0f);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.model = lnv_store_model(store);
    bd.path = "auth.pass_field";
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_REQUIRE(lnv_node_bind(f.ui, tf, LNV_PROP_TEXT, &bd, NULL) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(f.ui, cid, &custom_pw) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_name(f.ui, custom_pw, "vault_node") == LNV_OK);
    LNV_REQUIRE(lnv_node_set_string(f.ui, custom_pw, secret_prop, "CUSTOM_PROP_SECRET_XYZ") == LNV_OK);
    insp_set_wh_(f.ui, custom_pw, 180.0f, 28.0f);

    LNV_REQUIRE(lnv_node_append(f.ui, col, tf) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, col, custom_pw) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), col) == LNV_OK);
    insp_layout_(&f, 400.0f, 200.0f);

    for (mode = 0; mode < 2; ++mode) {
        const char *txt;
        lnv_strbuf_clear(&sb);
        opts = lnv_inspect_snapshot_opts_default();
        opts.flags |= LNV_INSPECT_SNAP_PROPERTIES;
        if (mode == 1) opts.flags |= LNV_INSPECT_SNAP_JSON;
        LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, &opts, &sb));
        txt = lnv_strbuf_cstr(&sb);
        /* ZERO password plaintexts anywhere in the entire output */
        LNV_CHECK(strstr(txt, "SENTINEL_PW_987654321") == NULL);
        LNV_CHECK(strstr(txt, "CUSTOM_PW_NAME_SECRET") == NULL);
        LNV_CHECK(strstr(txt, "CUSTOM_PW_VAL_SECRET") == NULL);
        LNV_CHECK(strstr(txt, "VCHILD_SECRET_112233") == NULL);
        LNV_CHECK(strstr(txt, "VCHILD_VAL_445566") == NULL);
        LNV_CHECK(strstr(txt, "CUSTOM_PROP_SECRET_XYZ") == NULL);
        /* Redaction marker present, and binding path allowed */
        LNV_CHECK(strstr(txt, "[REDACTED]") != NULL);
        LNV_CHECK(strstr(txt, "auth.pass_field") != NULL);
    }

    lnv_strbuf_destroy(&sb);
    /* Destroy UI before store because TextField holds a live binding to store. */
    lnv_ui_destroy(f.ui);
    f.ui = NULL;
    lnv_store_destroy(store);
    insp_fini_(&f);
}

/* ---- 5. Properties: only set properties (style/local/binding/anim), not defaults ------------ */

static void test_inspect_properties_sources(void)
{
    InspFixture f;
    LnvStrBuf sb;
    LnvInspectSnapshotOpts opts;
    LnvNode box, txt;
    LnvJsonDoc *doc = NULL;

    LNV_REQUIRE(insp_init_(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    lnv_strbuf_init(&sb, lnv_context_allocator(f.ctx));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_float(f.ui, box, LNV_PROP_FONT_SIZE, 20.0f) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_TEXT, &txt) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_name(f.ui, txt, "child_txt") == LNV_OK);
    LNV_REQUIRE(lnv_node_set_string(f.ui, txt, LNV_PROP_TEXT, "Hi") == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, box, txt) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), box) == LNV_OK);
    insp_layout_(&f, 300.0f, 100.0f);

    /* Snapshot just `txt`: `text` is LOCAL so included; `fontSize` is INHERITED and `opacity` is DEFAULT. */
    opts = lnv_inspect_snapshot_opts_default();
    opts.flags |= LNV_INSPECT_SNAP_PROPERTIES | LNV_INSPECT_SNAP_JSON;
    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, txt, &opts, &sb));
    LNV_REQUIRE(lnv_json_parse(lnv_context_allocator(f.ctx), lnv_strbuf_cstr(&sb), sb.len, NULL, &doc, NULL) == LNV_OK);
    {
        const LnvJsonValue *kids = lnv_json_find(lnv_json_root(doc), "children");
        const LnvJsonValue *node_v, *props_v;
        LNV_REQUIRE(lnv_json_type(kids) == LNV_JSON_ARRAY && lnv_json_count(kids) == 1u);
        node_v = lnv_json_at(kids, 0u);
        props_v = lnv_json_find(node_v, "properties");
        LNV_REQUIRE(lnv_json_type(props_v) == LNV_JSON_OBJECT);
        LNV_CHECK(lnv_json_find(props_v, "text") != NULL);
        LNV_CHECK(lnv_json_find(props_v, "opacity") == NULL);
        LNV_CHECK(lnv_json_find(props_v, "fontSize") == NULL);
    }
    lnv_json_doc_destroy(doc);
    lnv_strbuf_destroy(&sb);
    insp_fini_(&f);
}

static void test_inspect_numbers_and_end(void)
{
    InspFixture f;
    LnvStrBuf sb;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvInspectSnapshotOpts opts = lnv_inspect_snapshot_opts_default();
    const LnvValue left = lnv_value_length(lnv_length_dp(-1.125f));
    LnvNode page, n;

    LNV_REQUIRE(insp_init_(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    lnv_strbuf_init(&sb, lnv_context_allocator(f.ctx));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &page) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), page) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &n) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, page, n) == LNV_OK);
    insp_set_wh_(f.ui, n, 40.0f, 30.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_ABSOLUTE_LEFT, &left));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, n, LNV_PROP_OPACITY, 0.85f));
    fi.width = 300.0f;
    fi.height = 100.0f;
    fi.content_scale = 8.0f; /* places are rounded to whole pixels */
    LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f.ui));

    opts.flags |= LNV_INSPECT_SNAP_PROPERTIES;
    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, n, &opts, &sb));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "Panel -1.1,0 40x30") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "opacity=0.85") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "=-1.125") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "truncated") == NULL);

    /* Whoever reads the text has to know that there is more. */
    sb.len = 0u;
    opts = lnv_inspect_snapshot_opts_default();
    opts.max_nodes = 2u;
    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, page, NULL, &sb));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "truncated") == NULL);
    sb.len = 0u;
    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, (LnvNode){0u}, &opts, &sb));
    LNV_CHECK(sb.len > 24u && strcmp(lnv_strbuf_cstr(&sb) + sb.len - 24u, "\n(truncated: max_nodes)\n") == 0);
    lnv_strbuf_destroy(&sb);
    insp_fini_(&f);
}

/* ---- 6. OOM leaves `out` unchanged & zero leaks --------------------------------------------- */

typedef struct InspFailAlloc {
    LnvAllocator base;
    const LnvAllocator *inner;
    uint32_t fail_at;
    uint32_t count;
    bool tripped;
} InspFailAlloc;

static void *insp_fa_alloc_(void *user, size_t size, size_t align)
{
    InspFailAlloc *fa = (InspFailAlloc *)user;
    if (fa->count++ == fa->fail_at) {
        fa->tripped = true;
        return NULL;
    }
    return fa->inner->alloc(fa->inner->user, size, align);
}

static void *insp_fa_realloc_(void *user, void *ptr, size_t old_sz, size_t new_sz, size_t align)
{
    InspFailAlloc *fa = (InspFailAlloc *)user;
    if (fa->count++ == fa->fail_at) {
        fa->tripped = true;
        return NULL;
    }
    return fa->inner->realloc(fa->inner->user, ptr, old_sz, new_sz, align);
}

static void insp_fa_free_(void *user, void *ptr, size_t size, size_t align)
{
    InspFailAlloc *fa = (InspFailAlloc *)user;
    fa->inner->free(fa->inner->user, ptr, size, align);
}

static LnvMachine *insp_machine_(InspFixture *f, LnvNode *out_box);

static void test_inspect_oom_leaves_out_unchanged(void)
{
    InspFixture part;
    LnvMachine *m;
    LnvNode box = {0u};
    LnvTrackingAllocator tracker;
    InspFailAlloc fa;
    LnvAllocStats stats;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngineDesc td;
    LnvTextEngine *te = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode col, none;
    int i, mode;
    uint32_t k;
    none.id = 0u;

    LNV_REQUIRE(lnv_tracking_allocator_init(&tracker, lnv_default_allocator()) == LNV_OK);
    fa.base = lnv_allocator_init();
    fa.base.alloc = insp_fa_alloc_;
    fa.base.realloc = insp_fa_realloc_;
    fa.base.free = insp_fa_free_;
    fa.base.user = &fa;
    fa.inner = &tracker.iface;
    fa.fail_at = UINT32_MAX;
    fa.count = 0u;
    fa.tripped = false;

    cd.allocator = &fa.base;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    LNV_REQUIRE(lnv_text_engine_create(ctx, &td, &te) == LNV_OK);
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    for (i = 0; i < 12; ++i) {
        LnvNode b;
        char nm[24];
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK);
        (void)snprintf(nm, sizeof(nm), "btn_%d", i);
        LNV_REQUIRE(lnv_node_set_name(ui, b, nm) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, b, LNV_PROP_TEXT, "SomeButtonTextForOomSweep") == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, b) == LNV_OK);
    }
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), col) == LNV_OK);
    memset(&part, 0, sizeof(part));
    part.ctx = ctx;
    part.ui = ui;
    m = insp_machine_(&part, &box);
    LNV_CHECK_OK(lnv_node_machine_set_bool(ui, box, "held", true));
    {
        LnvUiFrameInfo fi;
        memset(&fi, 0, sizeof(fi));
        fi.size = (uint32_t)sizeof(fi);
        fi.width = 400.0f;
        fi.height = 400.0f;
        fi.content_scale = 1.0f;
        fi.time_ns = 16000000LL;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
    }

    for (mode = 0; mode < 2; ++mode) {
        for (k = 0u; k < 40u; ++k) {
            LnvStrBuf sb;
            LnvInspectSnapshotOpts opts = lnv_inspect_snapshot_opts_default();
            LnvResult r;
            lnv_strbuf_init(&sb, &tracker.iface);
            opts.flags |= LNV_INSPECT_SNAP_PROPERTIES;
            if (mode == 1) opts.flags |= LNV_INSPECT_SNAP_JSON;
            LNV_REQUIRE(lnv_strbuf_append_cstr(&sb, "PREFIX!") == LNV_OK);
            fa.count = 0u;
            fa.fail_at = k;
            fa.tripped = false;
            r = lnv_inspect_snapshot(ui, LNV_VIEWPORT_MAIN, none, &opts, &sb);
            fa.fail_at = UINT32_MAX;
            if (fa.tripped) {
                LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                LNV_CHECK_EQ_U64(sb.len, 7u);
                LNV_CHECK(strcmp(lnv_strbuf_cstr(&sb), "PREFIX!") == 0);
                lnv_strbuf_destroy(&sb);
            } else {
                LNV_CHECK_EQ_INT(r, LNV_OK);
                LNV_CHECK(sb.len > 7u);
                lnv_strbuf_destroy(&sb);
                break;
            }
        }
    }

    lnv_ui_destroy(ui);
    lnv_machine_release(m);
    lnv_text_engine_destroy(te);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &stats);
    LNV_CHECK_EQ_U64(stats.live_count, 0u);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ---- 7. Read-only inside event callback ----------------------------------------------------- */

typedef struct InspCbCtx {
    LnvResult result;
    size_t len;
} InspCbCtx;

static void insp_on_click_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    InspCbCtx *c = (InspCbCtx *)user;
    LnvStrBuf sb;
    LnvNode none;
    LNV_UNUSED(ev);
    none.id = 0u;
    lnv_strbuf_init(&sb, lnv_context_allocator(lnv_ui_context(ui)));
    c->result = lnv_inspect_snapshot(ui, LNV_VIEWPORT_MAIN, none, NULL, &sb);
    c->len = sb.len;
    lnv_strbuf_destroy(&sb);
}

static void test_inspect_in_callback(void)
{
    InspFixture f;
    LnvNode btn;
    InspCbCtx cb;
    LnvRect b_before, b_after;

    LNV_REQUIRE(insp_init_(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_string(f.ui, btn, LNV_PROP_TEXT, "ClickMe") == LNV_OK);
    insp_set_wh_(f.ui, btn, 100.0f, 32.0f);
    LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), btn) == LNV_OK);
    cb.result = LNV_ERR_PRECONDITION;
    cb.len = 0u;
    LNV_REQUIRE(lnv_node_on(f.ui, btn, LNV_UI_EVENT_CLICK, LNV_PHASE_BUBBLE, insp_on_click_cb_, &cb, NULL) == LNV_OK);
    insp_layout_(&f, 300.0f, 200.0f);

    b_before = lnv_node_window_bounds(f.ui, btn);
    LNV_CHECK_OK(lnv_ui_semantic_action(f.ui, btn, LNV_SEM_ACTION_CLICK, NULL));
    b_after = lnv_node_window_bounds(f.ui, btn);

    LNV_CHECK_EQ_INT(cb.result, LNV_OK);
    LNV_CHECK(cb.len > 0u);
    LNV_CHECK_NEAR(b_before.x, b_after.x, 1e-4);
    LNV_CHECK_NEAR(b_before.w, b_after.w, 1e-4);
    insp_fini_(&f);
}

/* ---- 8. All built-in widgets reference text (one file for all built-in widgets) ------------- */

static uint32_t ref_lv_count_(const LnvListModel *m) { LNV_UNUSED(m); return 2u; }
static uint64_t ref_lv_key_(const LnvListModel *m, uint32_t i) { LNV_UNUSED(m); return (uint64_t)(i + 1u); }
static LnvResult ref_lv_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *u, uint64_t *tok)
{
    LNV_UNUSED(m); LNV_UNUSED(fn); LNV_UNUSED(u);
    if (tok != NULL) *tok = 1u;
    return LNV_OK;
}
static void ref_lv_unsub_(LnvListModel *m, uint64_t tok) { LNV_UNUSED(m); LNV_UNUSED(tok); }
static LnvResult ref_lv_create_(LnvUi *ui, uint32_t vt, void *user, LnvNode *out)
{
    LNV_UNUSED(vt);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out);
}
static void ref_lv_bind_(LnvUi *ui, LnvNode node, const LnvListModel *m, uint32_t idx, void *user)
{
    LNV_UNUSED(m);
    LNV_UNUSED(user);
    (void)lnv_node_set_string(ui, node, LNV_PROP_TEXT, idx == 0u ? "row0" : "row1");
}

static LnvFontCollection *ref_load_font_(LnvTextEngine *te)
{
    LnvFontCollection *fc = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource src;
    memset(&src, 0, sizeof(src));
    src.path = LNV_TEST_INSPECT_FONT_PATH;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    (void)lnv_font_collection_create(te, &fcd, &fc);
    return fc;
}

static LnvNode ref_add_(LnvUi *ui, LnvNode parent, LnvWidgetClassId wid, const char *name, float w, float h)
{
    LnvNode n;
    n.id = 0u;
    if (lnv_node_create(ui, wid, &n) == LNV_OK) {
        if (name != NULL) (void)lnv_node_set_name(ui, n, name);
        insp_set_wh_(ui, n, w, h);
        (void)lnv_node_append(ui, parent, n);
    }
    return n;
}

static void test_inspect_all_builtin_widgets_ref(void)
{
    InspFixture f;
    LnvStrBuf sb;
    LnvNode col, n, c1, c2, none;
    LnvListModel lv_model;
    LnvListModelVtbl lv_vtbl;
    LnvListViewDelegate lv_del;
    LnvFontCollection *fc = NULL;
    LnvWidgetClassId sarea_cls = 0u;
    none.id = 0u;

    LNV_REQUIRE(insp_init_(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    fc = ref_load_font_(f.te);
    LNV_REQUIRE(fc != NULL);
    LNV_REQUIRE(lnv_ui_set_fonts(f.ui, fc) == LNV_OK);
    lnv_font_collection_release(fc);
    LNV_REQUIRE(lnv_ui_register_widget_calendar(f.ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_date_time_picker(f.ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_color_picker(f.ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_color_well(f.ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_font_picker(f.ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_scroll_area(f.ui) == LNV_OK);
    {
        LnvWidgetClassDesc scd = lnv_widget_class_desc_default();
        scd.name = "RefScrollArea";
        scd.base = "ScrollArea";
        LNV_REQUIRE(lnv_ui_register_widget(f.ui, &scd, &sarea_cls) == LNV_OK);
    }
    lnv_strbuf_init(&sb, lnv_context_allocator(f.ctx));

    col = ref_add_(f.ui, lnv_ui_root(f.ui), LNV_WIDGET_COLUMN, "all_widgets", 400.0f, 3000.0f);
    LNV_REQUIRE(col.id != 0u);

    /* Layout widgets */
    (void)ref_add_(f.ui, col, LNV_WIDGET_ABSOLUTE, "w_abs", 120.0f, 24.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_DOCK, "w_dock", 120.0f, 24.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_GRID, "w_grid", 120.0f, 24.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_PANEL, "w_panel", 120.0f, 24.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_ROW, "w_row", 120.0f, 24.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_SCROLL_VIEW, "w_scroll", 120.0f, 24.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_STACK, "w_stack", 120.0f, 24.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_WINDOW, "w_window", 120.0f, 24.0f);

    /* Basic widgets */
    n = ref_add_(f.ui, col, LNV_WIDGET_BUTTON, "w_button", 120.0f, 24.0f);
    (void)lnv_node_set_string(f.ui, n, LNV_PROP_TEXT, "Save");
    (void)ref_add_(f.ui, col, LNV_WIDGET_CANVAS, "w_canvas", 120.0f, 24.0f);
    n = ref_add_(f.ui, col, LNV_WIDGET_CHECK_BOX, "w_check", 120.0f, 24.0f);
    (void)lnv_node_set_string(f.ui, n, LNV_PROP_TEXT, "Agree");
    (void)lnv_node_set_bool(f.ui, n, LNV_PROP_CHECKED, true);
    (void)ref_add_(f.ui, col, LNV_WIDGET_ICON, "w_icon", 24.0f, 24.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_IMAGE, "w_image", 24.0f, 24.0f);
    n = ref_add_(f.ui, col, LNV_WIDGET_PROGRESS_BAR, "w_progress", 120.0f, 16.0f);
    (void)lnv_node_set_float(f.ui, n, LNV_PROP_VALUE, 50.0f);
    n = ref_add_(f.ui, col, LNV_WIDGET_RADIO_BUTTON, "w_radio", 120.0f, 24.0f);
    (void)lnv_node_set_string(f.ui, n, LNV_PROP_TEXT, "OptA");
    n = ref_add_(f.ui, col, LNV_WIDGET_SLIDER, "w_slider", 120.0f, 24.0f);
    (void)lnv_node_set_float(f.ui, n, LNV_PROP_VALUE, 25.0f);
    n = ref_add_(f.ui, col, LNV_WIDGET_SWITCH, "w_switch", 120.0f, 24.0f);
    (void)lnv_node_set_string(f.ui, n, LNV_PROP_TEXT, "Dark");
    n = ref_add_(f.ui, col, LNV_WIDGET_TEXT, "w_text", 120.0f, 24.0f);
    (void)lnv_node_set_string(f.ui, n, LNV_PROP_TEXT, "Hello");
    n = ref_add_(f.ui, col, LNV_WIDGET_TEXT_FIELD, "w_tf", 120.0f, 24.0f);
    (void)lnv_node_set_string(f.ui, n, LNV_PROP_TEXT, "abc");
    n = ref_add_(f.ui, col, LNV_WIDGET_TOOLTIP, "w_tooltip", 120.0f, 24.0f);
    (void)lnv_node_set_string(f.ui, n, LNV_PROP_TEXT, "Tip");

    /* Extended widgets */
    n = ref_add_(f.ui, col, LNV_WIDGET_LIST_VIEW, "w_list", 120.0f, 60.0f);
    memset(&lv_vtbl, 0, sizeof(lv_vtbl));
    lv_vtbl.size = (uint32_t)sizeof(lv_vtbl);
    lv_vtbl.count = ref_lv_count_;
    lv_vtbl.item_key = ref_lv_key_;
    lv_vtbl.subscribe = ref_lv_sub_;
    lv_vtbl.unsubscribe = ref_lv_unsub_;
    lv_model.vtbl = &lv_vtbl;
    lv_del = lnv_list_view_delegate_default();
    lv_del.create_item = ref_lv_create_;
    lv_del.bind_item = ref_lv_bind_;
    (void)lnv_list_view_set_model(f.ui, n, &lv_model);
    (void)lnv_list_view_set_delegate(f.ui, n, &lv_del);
    (void)lnv_node_set_float(f.ui, n, LNV_PROP_ITEM_EXTENT, 24.0f);

    n = ref_add_(f.ui, col, LNV_WIDGET_SPLIT_VIEW, "w_split", 120.0f, 40.0f);
    (void)ref_add_(f.ui, n, LNV_WIDGET_PANEL, "sp_a", 50.0f, 40.0f);
    (void)ref_add_(f.ui, n, LNV_WIDGET_PANEL, "sp_b", 50.0f, 40.0f);

    n = ref_add_(f.ui, col, LNV_WIDGET_DIALOG, "w_dialog", 120.0f, 40.0f);
    (void)lnv_node_set_string(f.ui, n, LNV_PROP_TITLE, "Confirm");
    n = ref_add_(f.ui, col, LNV_WIDGET_MENU, "w_menu", 120.0f, 48.0f);
    c1 = ref_add_(f.ui, n, LNV_WIDGET_MENU_ITEM, "w_mi", 120.0f, 24.0f);
    (void)lnv_node_set_string(f.ui, c1, LNV_PROP_TEXT, "Open");
    (void)ref_add_(f.ui, n, LNV_WIDGET_MENU_SEPARATOR, "w_msep", 120.0f, 4.0f);
    n = ref_add_(f.ui, col, LNV_WIDGET_TAB_VIEW, "w_tabs", 120.0f, 60.0f);
    c1 = ref_add_(f.ui, n, LNV_WIDGET_PANEL, "tab_p0", 120.0f, 30.0f);
    (void)lnv_node_set_string(f.ui, c1, LNV_PROP_TAB_VIEW_TITLE, "First");
    c2 = ref_add_(f.ui, n, LNV_WIDGET_PANEL, "tab_p1", 120.0f, 30.0f);
    (void)lnv_node_set_string(f.ui, c2, LNV_PROP_TAB_VIEW_TITLE, "Second");

    /* Pro & workbench widgets */
    n = ref_add_(f.ui, col, LNV_WIDGET_TEXT_AREA, "w_ta", 120.0f, 40.0f);
    (void)lnv_node_set_string(f.ui, n, LNV_PROP_TEXT, "line1");
    (void)ref_add_(f.ui, col, LNV_WIDGET_COMBO_BOX, "w_combo", 120.0f, 24.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_TOAST, "w_toast", 120.0f, 24.0f);
    n = ref_add_(f.ui, col, LNV_WIDGET_SPIN_BOX, "w_spin", 120.0f, 24.0f);
    (void)lnv_node_set_float(f.ui, n, LNV_PROP_VALUE, 10.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_RICH_TEXT, "w_rich", 120.0f, 24.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_TABLE_VIEW, "w_table", 120.0f, 40.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_TREE_VIEW, "w_tree", 120.0f, 40.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_PROPERTY_GRID, "w_pgrid", 120.0f, 40.0f);
    n = ref_add_(f.ui, col, LNV_WIDGET_DOCK_SPACE, "w_dockspace", 120.0f, 60.0f);
    {
        LnvDockPanelDesc dpd = lnv_dock_panel_desc_default();
        LnvNode dp_content;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &dp_content) == LNV_OK);
        (void)lnv_node_set_name(f.ui, dp_content, "dp_body");
        dpd.panel_id = "p1";
        dpd.title_utf8 = "Editor";
        dpd.content = dp_content;
        (void)lnv_dock_space_add_panel(f.ui, n, &dpd, NULL, LNV_DOCK_DROP_CENTER, 0.5f);
    }
    n = ref_add_(f.ui, col, LNV_WIDGET_STATUS_BAR, "w_sbar", 120.0f, 24.0f);
    {
        LnvStatusSectionDesc sec = lnv_status_section_desc_default();
        sec.section_id = "enc";
        sec.text_utf8 = "UTF-8";
        (void)lnv_status_bar_set_sections(f.ui, n, &sec, 1u);
    }
    (void)ref_add_(f.ui, col, LNV_WIDGET_TOOL_BAR, "w_tbar", 120.0f, 24.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_COMMAND_PALETTE, "w_palette", 120.0f, 40.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_MENU_BAR, "w_mbar", 120.0f, 24.0f);

    /* Standalone pickers & ScrollArea (pinned dates so output never depends on clock) */
    n = ref_add_(f.ui, col, LNV_WIDGET_CALENDAR, "w_cal", 220.0f, 200.0f);
    (void)lnv_node_set_string(f.ui, n, LNV_PROP_TODAY, "2026-06-15");
    (void)lnv_node_set_string(f.ui, n, LNV_PROP_DATE, "2026-06-15");
    n = ref_add_(f.ui, col, LNV_WIDGET_DATE_TIME_PICKER, "w_dtp", 180.0f, 28.0f);
    (void)lnv_node_set_string(f.ui, n, LNV_PROP_DATE_TIME, "2026-06-15T09:30:00");
    (void)ref_add_(f.ui, col, LNV_WIDGET_COLOR_PICKER, "w_cpick", 200.0f, 160.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_COLOR_WELL, "w_cwell", 48.0f, 28.0f);
    (void)ref_add_(f.ui, col, LNV_WIDGET_FONT_PICKER, "w_fpick", 160.0f, 28.0f);
    (void)ref_add_(f.ui, col, sarea_cls, "w_sarea", 120.0f, 40.0f);

    insp_layout_(&f, 400.0f, 3000.0f);
    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, NULL, &sb));

    {
        const char *upd = getenv("LNV_UPDATE_INSPECT_REF");
        if (upd != NULL && strcmp(upd, "1") == 0) {
            LNV_CHECK_OK(lnv_fs_write_all(LNV_TEST_INSPECT_REF_PATH, lnv_strbuf_cstr(&sb), sb.len, LNV_FS_REPLACE));
        } else {
            FILE *fp = fopen(LNV_TEST_INSPECT_REF_PATH, "rb");
            LnvStrBuf ref;
            char tmp[1024];
            size_t got;
            lnv_strbuf_init(&ref, lnv_context_allocator(f.ctx));
            LNV_REQUIRE(fp != NULL);
            while ((got = fread(tmp, 1u, sizeof(tmp), fp)) > 0u) {
                LNV_REQUIRE(lnv_strbuf_append(&ref, lnv_str_make(tmp, got)) == LNV_OK);
            }
            fclose(fp);
            LNV_CHECK_EQ_U64(sb.len, ref.len);
            if (sb.len != ref.len || memcmp(lnv_strbuf_cstr(&sb), lnv_strbuf_cstr(&ref), sb.len) != 0) {
                lnv_test_failf(__FILE__, __LINE__,
                               "all_widgets_ref mismatch (got %zu bytes vs ref %zu bytes)",
                               sb.len, ref.len);
            }
            lnv_strbuf_destroy(&ref);
        }
    }

    lnv_strbuf_destroy(&sb);
    insp_fini_(&f);
}

/* ---- 9. Randomized UI trees never crash + 10,000-node snapshot ------------------------------ */

static uint32_t insp_rng_(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static void test_inspect_randomized_and_10k(void)
{
    InspFixture f;
    LnvStrBuf sb;
    LnvInspectSnapshotOpts opts;
    LnvNode parents[64], none;
    uint32_t pcount = 1u, rng = 0x51A7BEEFu;
    int i;
    none.id = 0u;

    LNV_REQUIRE(insp_init_(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    lnv_strbuf_init(&sb, lnv_context_allocator(f.ctx));

    parents[0] = lnv_ui_root(f.ui);
    for (i = 0; i < 120; ++i) {
        static const LnvWidgetClassId k_kinds[] = {
            LNV_WIDGET_COLUMN, LNV_WIDGET_ROW, LNV_WIDGET_PANEL,
            LNV_WIDGET_BUTTON, LNV_WIDGET_TEXT, LNV_WIDGET_TEXT_FIELD, LNV_WIDGET_CHECK_BOX
        };
        LnvWidgetClassId wid = k_kinds[insp_rng_(&rng) % (sizeof(k_kinds) / sizeof(k_kinds[0]))];
        LnvNode par = parents[insp_rng_(&rng) % pcount];
        LnvNode n;
        if (lnv_node_create(f.ui, wid, &n) != LNV_OK) continue;
        if (wid == LNV_WIDGET_TEXT_FIELD && (insp_rng_(&rng) & 3u) == 0u) {
            (void)lnv_node_set_bool(f.ui, n, LNV_PROP_PASSWORD, true);
            (void)lnv_node_set_string(f.ui, n, LNV_PROP_TEXT, "RAND_SECRET_000");
        } else if (wid == LNV_WIDGET_BUTTON || wid == LNV_WIDGET_TEXT || wid == LNV_WIDGET_CHECK_BOX) {
            (void)lnv_node_set_string(f.ui, n, LNV_PROP_TEXT, "item");
        }
        if ((insp_rng_(&rng) & 7u) == 0u) {
            (void)lnv_node_set_enum(f.ui, n, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_COLLAPSED);
        }
        if (lnv_node_append(f.ui, par, n) == LNV_OK &&
            (wid == LNV_WIDGET_COLUMN || wid == LNV_WIDGET_ROW) &&
            pcount < 64u) {
            parents[pcount++] = n;
        }
    }
    insp_layout_(&f, 640.0f, 480.0f);

    opts = lnv_inspect_snapshot_opts_default();
    opts.flags |= LNV_INSPECT_SNAP_PROPERTIES | LNV_INSPECT_SNAP_JSON;
    LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, &opts, &sb));
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "RAND_SECRET_000") == NULL);
    {
        LnvJsonDoc *doc = NULL;
        LNV_CHECK_OK(lnv_json_parse(lnv_context_allocator(f.ctx), lnv_strbuf_cstr(&sb), sb.len, NULL, &doc, NULL));
        lnv_json_doc_destroy(doc);
    }
    lnv_strbuf_destroy(&sb);
    insp_fini_(&f);

    /* 10,000-node tree snapshot */
    LNV_REQUIRE(insp_init_(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    lnv_strbuf_init(&sb, lnv_context_allocator(f.ctx));
    {
        LnvNode col;
        int64_t t0, t1;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), col) == LNV_OK);
        for (i = 0; i < 10000; ++i) {
            LnvNode p;
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &p) == LNV_OK);
            insp_set_wh_(f.ui, p, 40.0f, 4.0f);
            LNV_REQUIRE(lnv_node_append(f.ui, col, p) == LNV_OK);
        }
        insp_layout_(&f, 400.0f, 40000.0f);
        t0 = lnv_time_now_ns();
        LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, none, NULL, &sb));
        t1 = lnv_time_now_ns();
        LNV_CHECK(sb.len > 100000u);
        (void)fprintf(stdout, "  [inspect 10k nodes text: %.2f ms, %zu bytes]\n",
                      (double)(t1 - t0) / 1e6, sb.len);
    }
    lnv_strbuf_destroy(&sb);
    insp_fini_(&f);
}

/* ---- 11. State machines (RFC-0058 section 11) ------------------------------------------------- */

/* A panel with a Text named "list" in it: idle, armed while `held`, busy on `go`. */
static LnvMachine *insp_machine_(InspFixture *f, LnvNode *out_box)
{
    LnvMachineSetter armed[2], busy;
    LnvMachineState states[3];
    LnvMachineTransition ways[3];
    LnvMachineInput inputs[3];
    LnvMachineTest held;
    LnvMachineDesc md = lnv_machine_desc_default();
    LnvMachine *m = NULL;
    LnvNode list = {0u};
    memset(armed, 0, sizeof(armed));
    memset(&busy, 0, sizeof(busy));
    memset(states, 0, sizeof(states));
    memset(ways, 0, sizeof(ways));
    memset(inputs, 0, sizeof(inputs));
    memset(&held, 0, sizeof(held));
    armed[0].target = "list";
    armed[0].property = "translateY";
    armed[0].value = lnv_value_float(40.0f);
    armed[1].property = "opacity";
    armed[1].value = lnv_value_float(0.5f);
    busy.property = "opacity";
    busy.value = lnv_value_float(0.5f);
    states[0].name = "idle";
    states[1].name = "armed";
    states[1].setters = armed;
    states[1].setter_count = 2u;
    states[2].name = "busy";
    states[2].setters = &busy;
    states[2].setter_count = 1u;
    inputs[0].name = "distance";
    inputs[0].initial = lnv_value_float(0.0f);
    inputs[1].name = "held";
    inputs[1].initial = lnv_value_bool(false);
    inputs[2].name = "go";
    inputs[2].trigger = true;
    held.input = "held";
    held.op = LNV_MACHINE_EQ;
    held.number = 1.0f;
    ways[0].from = "idle";
    ways[0].to = "armed";
    ways[0].tests = &held;
    ways[0].test_count = 1u;
    ways[1].from = "armed";
    ways[1].to = "busy";
    ways[1].trigger = "go";
    ways[2].from = "busy";
    ways[2].to = "idle";
    ways[2].after_ns = 5000000000LL;
    md.states = states;
    md.state_count = 3u;
    md.transitions = ways;
    md.transition_count = 3u;
    md.inputs = inputs;
    md.input_count = 3u;
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_PANEL, out_box));
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_TEXT, &list));
    LNV_CHECK_OK(lnv_node_set_name(f->ui, list, "list"));
    LNV_CHECK_OK(lnv_node_append(f->ui, *out_box, list));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), *out_box));
    LNV_CHECK_OK(lnv_machine_create(f->ctx, &md, &m));
    LNV_CHECK_OK(lnv_node_set_machine(f->ui, *out_box, m));
    return m;
}

static void insp_at_(InspFixture *f, int64_t ms)
{
    LnvUiFrameInfo fi;
    memset(&fi, 0, sizeof(fi));
    fi.size = (uint32_t)sizeof(fi);
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = 16000000LL + ms * 1000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

/* The line of the machine in the text of `box`; "" if there is none. */
static const char *insp_line_(InspFixture *f, LnvNode box, uint32_t flags, LnvStrBuf *sb)
{
    LnvInspectSnapshotOpts opts = lnv_inspect_snapshot_opts_default();
    const char *at;
    opts.flags = flags;
    lnv_strbuf_clear(sb);
    LNV_CHECK_OK(lnv_inspect_snapshot(f->ui, LNV_VIEWPORT_MAIN, box, &opts, sb));
    at = strstr(lnv_strbuf_cstr(sb), "machine: ");
    return at != NULL ? at : "";
}

#define INSP_LINE_(text) \
    LNV_CHECK(strncmp(insp_line_(&f, box, LNV_INSPECT_SNAP_PROPERTIES, &sb), text "\n", sizeof(text "\n") - 1u) == 0)

static void test_inspect_machine(void)
{
    InspFixture f;
    LnvStrBuf sb;
    LnvNode box = {0u};
    LnvMachine *m;
    LNV_REQUIRE(insp_init_(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    lnv_strbuf_init(&sb, lnv_context_allocator(f.ctx));
    m = insp_machine_(&f, &box);
    insp_at_(&f, 0);
    insp_at_(&f, 30);
    INSP_LINE_("machine: idle, for 30 ms; inputs: distance=0, held=false");
    LNV_CHECK(insp_line_(&f, box, LNV_INSPECT_SNAP_BOUNDS | LNV_INSPECT_SNAP_SEMANTICS, &sb)[0] == '\0');

    LNV_CHECK_OK(lnv_node_machine_set_bool(f.ui, box, "held", true));
    LNV_CHECK_OK(lnv_node_machine_set_number(f.ui, box, "distance", 71.5f));
    insp_at_(&f, 40);
    insp_at_(&f, 60);
    INSP_LINE_("machine: armed, for 20 ms, from idle by condition; moving: list.translateY, self.opacity; inputs: distance=71.5, held=true");
    /* Another line below that of the node, one step further in; the children come after it. */
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "\n  machine: armed") != NULL);
    LNV_CHECK(strstr(lnv_strbuf_cstr(&sb), "\n  Text #list") > strstr(lnv_strbuf_cstr(&sb), "machine: armed"));

    insp_at_(&f, 1000);
    INSP_LINE_("machine: armed, for 960 ms, from idle by condition; inputs: distance=71.5, held=true");
    LNV_CHECK_OK(lnv_node_machine_fire(f.ui, box, "go"));
    insp_at_(&f, 1010);
    insp_at_(&f, 1020);
    INSP_LINE_("machine: busy, for 10 ms, from armed by trigger go; moving: list.translateY; inputs: distance=71.5, held=true");
    LNV_CHECK_OK(lnv_node_machine_set_bool(f.ui, box, "held", false));
    insp_at_(&f, 6010);
    insp_at_(&f, 6020);
    INSP_LINE_("machine: idle, for 10 ms, from busy by time; moving: self.opacity; inputs: distance=71.5, held=false");
    LNV_CHECK_OK(lnv_node_machine_go(f.ui, box, "busy"));
    insp_at_(&f, 6030);
    LNV_CHECK(strncmp(insp_line_(&f, box, LNV_INSPECT_SNAP_PROPERTIES, &sb), "machine: busy, for 0 ms, from idle by go;", 41u) == 0);

    LNV_CHECK_OK(lnv_node_set_machine(f.ui, box, NULL));
    LNV_CHECK(insp_line_(&f, box, LNV_INSPECT_SNAP_PROPERTIES, &sb)[0] == '\0');
    lnv_machine_release(m);
    lnv_strbuf_destroy(&sb);
    insp_fini_(&f);
}

static void test_inspect_machine_stopped(void)
{
    InspFixture f;
    LnvStrBuf sb;
    LnvNode box = {0u};
    LnvMachine *m = NULL;
    LnvMachineDesc md = lnv_machine_desc_default();
    LnvMachineState states[2];
    LnvMachineTransition ways[2];
    LnvMachineInput input;
    LnvMachineTest on;
    LNV_REQUIRE(insp_init_(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    lnv_strbuf_init(&sb, lnv_context_allocator(f.ctx));
    memset(states, 0, sizeof(states));
    memset(ways, 0, sizeof(ways));
    memset(&input, 0, sizeof(input));
    memset(&on, 0, sizeof(on));
    states[0].name = "a";
    states[1].name = "b";
    input.name = "on";
    input.initial = lnv_value_bool(true);
    on.input = "on";
    on.op = LNV_MACHINE_EQ;
    on.number = 1.0f;
    ways[0].from = "a";
    ways[0].to = "b";
    ways[1].from = "b";
    ways[1].to = "a";
    ways[0].tests = ways[1].tests = &on;
    ways[0].test_count = ways[1].test_count = 1u;
    md.states = states;
    md.transitions = ways;
    md.state_count = md.transition_count = 2u;
    md.inputs = &input;
    md.input_count = 1u;
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(f.ui, lnv_ui_root(f.ui), box) == LNV_OK);
    LNV_REQUIRE(lnv_machine_create(f.ctx, &md, &m) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_machine(f.ui, box, m));
    insp_at_(&f, 0);
    INSP_LINE_("machine: a, for 0 ms, from b by condition; stopped: 8 transitions in one update (b <-> a); inputs: on=true");
    lnv_machine_release(m);
    lnv_strbuf_destroy(&sb);
    insp_fini_(&f);
}

static bool insp_json_is_(const LnvJsonValue *v, const char *text)
{
    const char *s = NULL;
    return lnv_json_get_cstr(v, &s) == LNV_OK && strcmp(s, text) == 0;
}

static double insp_json_num_(const LnvJsonValue *v)
{
    double d = -1.0;
    LNV_CHECK_OK(lnv_json_get_f64(v, &d));
    return d;
}

static void test_inspect_machine_json(void)
{
    InspFixture f;
    LnvStrBuf sb;
    LnvNode box = {0u};
    LnvMachine *m;
    int pretty;
    LNV_REQUIRE(insp_init_(&f, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    lnv_strbuf_init(&sb, lnv_context_allocator(f.ctx));
    m = insp_machine_(&f, &box);
    insp_at_(&f, 0);
    LNV_CHECK_OK(lnv_node_machine_set_bool(f.ui, box, "held", true));
    LNV_CHECK_OK(lnv_node_machine_set_number(f.ui, box, "distance", 71.0f));
    insp_at_(&f, 40);
    insp_at_(&f, 60);
    for (pretty = 0; pretty < 2; ++pretty) {
        LnvInspectSnapshotOpts opts = lnv_inspect_snapshot_opts_default();
        LnvJsonDoc *doc = NULL;
        const LnvJsonValue *mv, *list, *inputs;
        opts.flags |= LNV_INSPECT_SNAP_PROPERTIES | LNV_INSPECT_SNAP_JSON;
        opts.pretty = pretty != 0;
        lnv_strbuf_clear(&sb);
        LNV_CHECK_OK(lnv_inspect_snapshot(f.ui, LNV_VIEWPORT_MAIN, box, &opts, &sb));
        LNV_REQUIRE(lnv_json_parse(lnv_context_allocator(f.ctx), lnv_strbuf_cstr(&sb), sb.len, NULL, &doc, NULL) == LNV_OK);
        mv = lnv_json_find(lnv_json_at(lnv_json_find(lnv_json_root(doc), "children"), 0u), "machine");
        LNV_REQUIRE(lnv_json_type(mv) == LNV_JSON_OBJECT);
        LNV_CHECK(insp_json_is_(lnv_json_find(mv, "state"), "armed"));
        LNV_CHECK(insp_json_is_(lnv_json_find(mv, "from"), "idle"));
        LNV_CHECK(insp_json_is_(lnv_json_find(mv, "by"), "condition"));
        LNV_CHECK_NEAR(insp_json_num_(lnv_json_find(mv, "ms")), 20.0, 0.001);
        LNV_CHECK(lnv_json_find(mv, "trigger") == NULL && lnv_json_find(mv, "stopped") == NULL);
        list = lnv_json_find(mv, "moving");
        LNV_REQUIRE(lnv_json_type(list) == LNV_JSON_ARRAY && lnv_json_count(list) == 2u);
        LNV_CHECK(insp_json_is_(lnv_json_find(lnv_json_at(list, 0u), "target"), "list"));
        LNV_CHECK(insp_json_is_(lnv_json_find(lnv_json_at(list, 0u), "property"), "translateY"));
        LNV_CHECK(lnv_json_find(lnv_json_at(list, 1u), "target") == NULL);
        LNV_CHECK(insp_json_is_(lnv_json_find(lnv_json_at(list, 1u), "property"), "opacity"));
        inputs = lnv_json_find(mv, "inputs");
        LNV_REQUIRE(lnv_json_type(inputs) == LNV_JSON_OBJECT && lnv_json_count(inputs) == 2u);
        LNV_CHECK_NEAR(insp_json_num_(lnv_json_find(inputs, "distance")), 71.0, 0.001);
        LNV_CHECK(lnv_json_type(lnv_json_find(inputs, "held")) == LNV_JSON_BOOL);
        lnv_json_doc_destroy(doc);
    }
    lnv_machine_release(m);
    lnv_strbuf_destroy(&sb);
    insp_fini_(&f);
}

LNV_TEST_SUITE(inspect) = {
    {"inspect.numbers_and_end", test_inspect_numbers_and_end},
    {"inspect.preconditions_and_args", test_inspect_preconditions_and_args},
    {"inspect.text_format_and_truncation", test_inspect_text_format_and_truncation},
    {"inspect.json_and_limits", test_inspect_json_and_limits},
    {"inspect.password_redaction", test_inspect_password_redaction},
    {"inspect.properties_sources", test_inspect_properties_sources},
    {"inspect.oom_leaves_out_unchanged", test_inspect_oom_leaves_out_unchanged},
    {"inspect.in_callback", test_inspect_in_callback},
    {"inspect.all_builtin_widgets_ref", test_inspect_all_builtin_widgets_ref},
    {"inspect.randomized_and_10k", test_inspect_randomized_and_10k},
    {"inspect.machine", test_inspect_machine},
    {"inspect.machine_stopped", test_inspect_machine_stopped},
    {"inspect.machine_json", test_inspect_machine_json},
};
LNV_TEST_SUITE_COUNT(inspect);
