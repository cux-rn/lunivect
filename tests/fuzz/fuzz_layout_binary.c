/*
 * libFuzzer target: fuzz_layout_binary (T3-LAY-03, RFC-0015 §4, §9).
 *
 * Feeds arbitrary untrusted byte streams to `lnv_layout_load_binary`, and when a document passes
 * strict validation, exercises `lnv_layout_doc_create_theme`, headless `lnv_layout_instantiate`,
 * `lnv_ui_update`, `lnv_layout_apply_patch`, and teardown to verify zero crashes, zero OOB, and
 * bounded memory / zero leaks.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/layout.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static LnvContext *g_ctx = NULL;
static LnvUi      *g_ui  = NULL;
static LnvStore   *g_st  = NULL;

static void ensure_init_(void)
{
    LnvContextDesc cd;
    LnvValue v;
    if (g_ctx != NULL) return;
    cd = lnv_context_desc_default();
    if (lnv_context_create(&cd, &g_ctx) != LNV_OK) return;
    if (lnv_ui_create(g_ctx, NULL, &g_ui) != LNV_OK) return;
    (void)lnv_ui_register_builtin_widgets(g_ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED);
    if (lnv_store_create(g_ctx, NULL, &g_st) != LNV_OK) return;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_INT32;
    v.u.i = 2;
    (void)lnv_store_set(g_st, "count", &v);
    (void)lnv_store_set(g_st, "items.count", &v);
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = "fuzz";
    v.u.str.len = 4u;
    (void)lnv_store_set(g_st, "title", &v);
    (void)lnv_store_set(g_st, "items[0].name", &v);
    (void)lnv_store_set(g_st, "items[1].name", &v);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvLayoutLoadDesc ld;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvResult r;

    if (size > 131072u) return 0; /* keep fuzz iteration fast while exercising full limits */
    ensure_init_();
    if (g_ctx == NULL || g_ui == NULL || g_st == NULL) return 0;

    ld = lnv_layout_load_desc_default();
    ld.source_name = "<fuzz.lnvlb>";
    r = lnv_layout_load_binary(g_ctx, data, size, &ld, &doc, &diags);
    lnv_layout_diag_list_destroy(diags);

    if (r == LNV_OK && doc != NULL) {
        LnvLayoutDocKind k = lnv_layout_doc_kind(doc);
        if (k == LNV_LAYOUT_DOC_THEME || k == LNV_LAYOUT_DOC_STYLE_SHEET) {
            LnvTheme *th = NULL;
            if (lnv_layout_doc_create_theme(doc, NULL, &th) == LNV_OK && th != NULL) {
                lnv_theme_release(th);
            }
        } else if (k == LNV_LAYOUT_DOC_UI) {
            LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
            LnvLayoutInstance *inst = NULL;
            idesc.model = lnv_store_model(g_st);
            if (lnv_layout_instantiate(g_ui, doc, &idesc, &inst) == LNV_OK && inst != NULL) {
                LnvUiFrameInfo fi = lnv_ui_frame_info_default();
                fi.width = 640.0f;
                fi.height = 480.0f;
                fi.content_scale = 1.0f;
                fi.time_ns = 16 * LNV_NS_PER_MS;
                (void)lnv_ui_begin_frame(g_ui, &fi);
                (void)lnv_ui_update(g_ui);
                (void)lnv_layout_apply_patch(inst, doc, NULL);
                lnv_layout_instance_destroy(inst);
            }
        }
        lnv_layout_doc_release(doc);
    }
    return 0;
}
