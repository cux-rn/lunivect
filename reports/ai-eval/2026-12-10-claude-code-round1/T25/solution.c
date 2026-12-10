/*
 * T25 - Layout v1 hot reload that preserves live TextField state.
 *
 * The two documents below are byte-identical to solution.lnvl and patch.lnvl.
 * Because both declare `id = "noteInput"`, lnv_layout_apply_patch() re-uses the
 * existing node instead of recreating it, so the caret, selection and typed
 * text of the TextField survive the reload; `heading` keeps its identity and
 * only its text/gap change, and `subHeading` is created fresh.
 *
 * Owner-thread only: LnvUi and LnvLayoutInstance are owner-thread bound.
 */

#include "lunivect/layout.h"

#include <stdio.h>
#include <string.h>

#define TRY(ctx, expr)                                                          \
    do {                                                                        \
        r = (expr);                                                             \
        if (r != LNV_OK) {                                                      \
            fprintf(stderr, "%s failed (%d): %s\n", #expr, (int)r,              \
                    (ctx) ? lnv_context_last_error(ctx) : "no context");        \
            goto fail;                                                          \
        }                                                                       \
    } while (0)

/* solution.lnvl */
static const char k_notes_v1[] =
    "--! lnvl 1\n"
    "{ Column;\n"
    "    id = \"notesRoot\";\n"
    "    width = 480;\n"
    "    gap = 8;\n"
    "\n"
    "    { Text;\n"
    "        id = \"heading\";\n"
    "        text = \"Notes v1\";\n"
    "        fontSize = 18;\n"
    "        fontWeight = 700;\n"
    "    };\n"
    "    { TextField;\n"
    "        id = \"noteInput\";\n"
    "        width = \"100%\";\n"
    "        height = 36;\n"
    "        placeholder = \"Type a note...\";\n"
    "    };\n"
    "}\n";

/* patch.lnvl */
static const char k_notes_v2[] =
    "--! lnvl 1\n"
    "{ Column;\n"
    "    id = \"notesRoot\";\n"
    "    width = 480;\n"
    "    gap = 14;\n"
    "\n"
    "    { Text;\n"
    "        id = \"heading\";\n"
    "        text = \"Notes v2\";\n"
    "        fontSize = 18;\n"
    "        fontWeight = 700;\n"
    "    };\n"
    "    { Text;\n"
    "        id = \"subHeading\";\n"
    "        text = \"Live Patched\";\n"
    "        fontSize = 12;\n"
    "    };\n"
    "    { TextField;\n"
    "        id = \"noteInput\";\n"
    "        width = \"100%\";\n"
    "        height = 36;\n"
    "        placeholder = \"Type a note...\";\n"
    "    };\n"
    "}\n";

/*
 * Loads solution.lnvl, instantiates it under the UI root, then hot-reloads
 * patch.lnvl onto the same instance. On success the instance is handed to the
 * caller (it must stay alive for the patched tree to remain mounted) and must
 * later be released with lnv_skill_notes_destroy().
 */
LnvResult lnv_skill_notes_hot_reload(LnvContext *ctx, LnvUi *ui, LnvLayoutInstance **out_instance)
{
    LnvLayoutDoc *doc_v1 = NULL;
    LnvLayoutDoc *doc_v2 = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvResult r = LNV_OK;

    if (ctx == NULL || ui == NULL || out_instance == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_instance = NULL;

    /* ---- v1: parse + mount ------------------------------------------------ */
    TRY(ctx, lnv_layout_load_text(ctx, k_notes_v1, sizeof(k_notes_v1) - 1u, NULL, &doc_v1, NULL));

    idesc.parent = lnv_ui_root(ui);
    TRY(ctx, lnv_layout_instantiate(ui, doc_v1, &idesc, &inst));

    /* ---- v2: parse + patch in place --------------------------------------- */
    TRY(ctx, lnv_layout_load_text(ctx, k_notes_v2, sizeof(k_notes_v2) - 1u, NULL, &doc_v2, NULL));
    TRY(ctx, lnv_layout_apply_patch(inst, doc_v2, NULL));

    /* Both docs are reference counted; the instance holds whatever it needs. */
    lnv_layout_doc_release(doc_v2);
    doc_v2 = NULL;
    lnv_layout_doc_release(doc_v1);
    doc_v1 = NULL;

    *out_instance = inst;
    return LNV_OK;

fail:
    if (inst != NULL) lnv_layout_instance_destroy(inst);
    if (doc_v2 != NULL) lnv_layout_doc_release(doc_v2);
    if (doc_v1 != NULL) lnv_layout_doc_release(doc_v1);
    return r;
}

void lnv_skill_notes_destroy(LnvLayoutInstance *inst)
{
    if (inst != NULL) lnv_layout_instance_destroy(inst);
}
