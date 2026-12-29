/*
 * A program that shows layouts, from text and compiled ones, but never calls lnv_layout_enable_machines. layout.unused_machines looks
 * into its link map: nothing of the state machines may be there (RFC-0058 section 10). With LNV_TEST_USE_ALL_PARTS it calls it, which
 * proves that the check can see them. With LNV_TEST_ONLY_BINARY it has machines, but only from compiled layouts: then what checks
 * the text of a layout must not be there (layout.unused_checker). Nobody runs these programs.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "lunivect/layout.h"
#include "lunivect/ui.h"

int main(int argc, char **argv)
{
    int r = lnv_version() == 0u;
    LnvLayoutDoc *doc = NULL;
    LnvLayoutInstance *inst = NULL;
    LNV_UNUSED(argc);
    LNV_UNUSED(argv);
#if defined(LNV_TEST_USE_ALL_PARTS)
    r += (int)lnv_layout_enable_machines(NULL);
#endif
#if defined(LNV_TEST_ONLY_BINARY)
    r += (int)lnv_layout_enable_machines_binary(NULL);
#else
    r += (int)lnv_layout_load_text(NULL, NULL, 0u, NULL, &doc, NULL);
#endif
    r += (int)lnv_layout_load_binary(NULL, NULL, 0u, NULL, &doc, NULL);
    r += (int)lnv_layout_instantiate(NULL, doc, NULL, &inst);
    r += (int)lnv_layout_apply_patch(inst, doc, NULL);
    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc);
    return r;
}
