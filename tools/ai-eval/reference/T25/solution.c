#include "lunivect/layout.h"
#include <string.h>

LnvResult apply_notes_hot_reload(LnvContext *ctx, LnvUi *ui,
                                 const char *v1_src, const char *v2_src)
{
    LnvLayoutDoc *d1 = NULL, *d2 = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvResult r;

    r = lnv_layout_load_text(ctx, v1_src, strlen(v1_src), NULL, &d1, NULL);
    if (r != LNV_OK) goto fail;

    idesc.parent = lnv_ui_root(ui);
    r = lnv_layout_instantiate(ui, d1, &idesc, &inst);
    if (r != LNV_OK) goto fail;

    r = lnv_layout_load_text(ctx, v2_src, strlen(v2_src), NULL, &d2, NULL);
    if (r != LNV_OK) goto fail;

    r = lnv_layout_apply_patch(inst, d2, NULL);

fail:
    if (inst) lnv_layout_instance_destroy(inst);
    if (d2) lnv_layout_doc_release(d2);
    if (d1) lnv_layout_doc_release(d1);
    return r;
}
