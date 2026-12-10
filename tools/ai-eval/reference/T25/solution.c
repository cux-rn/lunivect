#include "lunivect/layout.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"
#include <stdbool.h>
#include <string.h>

LnvResult hot_reload_notes_preserving_text(LnvContext *ctx, LnvUi *ui,
                                           const char *v1_src, const char *v2_src,
                                           const char *draft_text, bool *out_preserved)
{
    LnvLayoutDoc *doc_v1 = NULL;
    LnvLayoutDoc *doc_v2 = NULL;
    LnvLayoutInstance *instance = NULL;
    LnvLayoutInstantiateDesc desc = lnv_layout_instantiate_desc_default();
    LnvNode input_before = {0u};
    LnvNode input_after = {0u};
    LnvValue readback;
    LnvResult rc;

    if (out_preserved != NULL) *out_preserved = false;
    rc = lnv_layout_load_text(ctx, v1_src, strlen(v1_src), NULL, &doc_v1, NULL);
    if (rc != LNV_OK) goto cleanup;

    desc.parent = lnv_ui_root(ui);
    rc = lnv_layout_instantiate(ui, doc_v1, &desc, &instance);
    if (rc != LNV_OK) goto cleanup;

    input_before = lnv_ui_find(ui, lnv_ui_root(ui), "noteInput");
    if (lnv_node_is_null(input_before)) {
        rc = LNV_ERR_NOT_FOUND;
        goto cleanup;
    }
    rc = lnv_node_set_string(ui, input_before, LNV_PROP_TEXT, draft_text);
    if (rc != LNV_OK) goto cleanup;

    rc = lnv_layout_load_text(ctx, v2_src, strlen(v2_src), NULL, &doc_v2, NULL);
    if (rc != LNV_OK) goto cleanup;
    rc = lnv_layout_apply_patch(instance, doc_v2, NULL);
    if (rc != LNV_OK) goto cleanup;

    input_after = lnv_ui_find(ui, lnv_ui_root(ui), "noteInput");
    memset(&readback, 0, sizeof(readback));
    rc = lnv_node_get(ui, input_after, LNV_PROP_TEXT, &readback);
    if (rc == LNV_OK && out_preserved != NULL && readback.type == LNV_VALUE_STRING
        && readback.u.str.ptr != NULL && strcmp(readback.u.str.ptr, draft_text) == 0) {
        *out_preserved = true;
    }

cleanup:
    if (instance != NULL) lnv_layout_instance_destroy(instance);
    if (doc_v2 != NULL) lnv_layout_doc_release(doc_v2);
    if (doc_v1 != NULL) lnv_layout_doc_release(doc_v1);
    return rc;
}
