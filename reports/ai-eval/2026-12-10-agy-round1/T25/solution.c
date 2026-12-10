#include "lunivect/layout.h"
#include <stddef.h>
#include <string.h>

#define TRY_GOTO(expr)              \
    do {                            \
        r = (expr);                 \
        if (r != LNV_OK) goto fail; \
    } while (0)

LnvResult lnv_t25_load_and_patch_notes(LnvContext *ctx,
                                       LnvUi *ui,
                                       const char *v1_source,
                                       const char *v2_source)
{
    LnvLayoutDoc *doc1 = NULL;
    LnvLayoutDoc *doc2 = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvResult r = LNV_OK;

    if (ctx == NULL || ui == NULL || v1_source == NULL || v2_source == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    TRY_GOTO(lnv_layout_load_text(ctx, v1_source, strlen(v1_source), NULL, &doc1, NULL));

    idesc.parent = lnv_ui_root(ui);
    TRY_GOTO(lnv_layout_instantiate(ui, doc1, &idesc, &inst));

    TRY_GOTO(lnv_layout_load_text(ctx, v2_source, strlen(v2_source), NULL, &doc2, NULL));
    TRY_GOTO(lnv_layout_apply_patch(inst, doc2, NULL));

fail:
    if (inst != NULL) {
        lnv_layout_instance_destroy(inst);
    }
    if (doc2 != NULL) {
        lnv_layout_doc_release(doc2);
    }
    if (doc1 != NULL) {
        lnv_layout_doc_release(doc1);
    }
    return r;
}
