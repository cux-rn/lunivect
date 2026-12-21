/*
 * Lunivect example: layout-demo (T3-LAY-03, RFC-0015 §6).
 *
 * Demonstrates:
 *  1. Loading `.lnvl` text and compiled `.lnvlb` binary via `lnv_layout_load_uri` (auto-dispatched
 *     on `"LNVL"` magic through `LnvDirFileSystem`);
 *  2. Instantiating into `LnvUi` with reactive `LnvStore` bindings and named event handlers
 *     (`lnv_ui_register_handler`), locating controls via `lnv_ui_find` path queries;
 *  3. Differential hot reload (`lnv_layout_apply_patch`) preserving `TextField` user input & focus.
 *
 * Usage: layout-demo [--res-dir DIR] [--bin FILE.lnvlb]
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct DemoState {
    LnvStore *store;
    uint32_t  play_clicks;
    uint32_t  reset_clicks;
    uint32_t  store_errors;   /* handlers cannot return an error: count failures, main checks them */
} DemoState;

static void on_play_clicked(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DemoState *ds = (DemoState *)user;
    LnvValue v;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ds->play_clicks++;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_INT32;
    v.u.i = (int32_t)(120 + (int)ds->play_clicks * 15);
    if (lnv_store_set(ds->store, "elapsed", &v) != LNV_OK) ds->store_errors++;
}

static void on_reset_clicked(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DemoState *ds = (DemoState *)user;
    LnvValue v;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ds->reset_clicks++;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_INT32;
    v.u.i = 0;
    if (lnv_store_set(ds->store, "elapsed", &v) != LNV_OK) ds->store_errors++;
}

static LnvResult step_ui(LnvUi *ui, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvResult r;
    fi.time_ns = t_ns;
    fi.width = 480.0f;
    fi.height = 320.0f;
    fi.content_scale = 1.0f;
    r = lnv_ui_begin_frame(ui, &fi);
    if (r == LNV_OK) r = lnv_ui_update(ui);
    return r;
}

/* Print every diagnostic of a failed load (file:line:column: code: message). */
static void print_diags(const LnvLayoutDiagList *diags)
{
    uint32_t i;
    for (i = 0; i < lnv_layout_diag_count(diags); ++i) {
        LnvLayoutDiag d;
        if (lnv_layout_diag_get(diags, i, &d) != LNV_OK) continue;
        fprintf(stderr, "%s:%u:%u: %s: %s\n", d.file, (unsigned)d.line, (unsigned)d.column, d.code, d.message);
    }
}

int main(int argc, char **argv)
{
    const char *res_dir = NULL;
    const char *bin_uri = NULL;
    const char *step = "";
    int i;
    int exit_code = 1;
    LnvResult r = LNV_OK;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvFileSystem *dfs = NULL;
    LnvStore *store = NULL;
    LnvUi *ui = NULL;
    LnvLayoutDoc *doc_v1 = NULL;
    LnvLayoutDoc *doc_v2 = NULL;
    LnvLayoutDoc *doc_bin = NULL;
    LnvLayoutDiagList *diags = NULL;
    LnvLayoutInstance *inst = NULL;
    LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvLayoutPatchStats stats;
    DemoState ds;
    LnvValue val;
    LnvNode search_box, play_btn, headline, badge;
    const char *txt;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--res-dir") == 0 && i + 1 < argc) {
            res_dir = argv[++i];
        } else if (strcmp(argv[i], "--bin") == 0 && i + 1 < argc) {
            bin_uri = argv[++i];
        }
    }
    if (res_dir == NULL) res_dir = ".";
    memset(&ds, 0, sizeof(ds));

    r = lnv_context_create(&cd, &ctx);
    if (r != LNV_OK) {
        fprintf(stderr, "layout-demo: lnv_context_create: %s\n", lnv_result_name(r));
        return 1;   /* no context to ask for details */
    }

    step = "lnv_dir_file_system_create";
    r = lnv_dir_file_system_create(NULL, res_dir, &dfs);
    if (r != LNV_OK) goto fail;
    step = "lnv_store_create";
    r = lnv_store_create(ctx, NULL, &store);
    if (r != LNV_OK) goto fail;

    memset(&val, 0, sizeof(val));
    val.type = LNV_VALUE_INT32;
    val.u.i = 42;
    step = "lnv_store_set(count)";
    r = lnv_store_set(store, "count", &val);
    if (r != LNV_OK) goto fail;
    val.u.i = 125;
    step = "lnv_store_set(elapsed)";
    r = lnv_store_set(store, "elapsed", &val);
    if (r != LNV_OK) goto fail;

    step = "lnv_ui_create";
    r = lnv_ui_create(ctx, NULL, &ui);
    if (r != LNV_OK) goto fail;
    step = "lnv_ui_register_builtin_widgets";
    r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);
    if (r != LNV_OK) goto fail;

    ds.store = store;
    step = "lnv_ui_register_handler(onPlay)";
    r = lnv_ui_register_handler(ui, "onPlay", on_play_clicked, &ds);
    if (r != LNV_OK) goto fail;
    step = "lnv_ui_register_handler(onReset)";
    r = lnv_ui_register_handler(ui, "onReset", on_reset_clicked, &ds);
    if (r != LNV_OK) goto fail;

    /* 1. Load `.lnvl` text from res:// URI. */
    ld.fs = dfs;
    step = "lnv_layout_load_uri(res://demo.lnvl)";
    r = lnv_layout_load_uri(ctx, "res://demo.lnvl", &ld, &doc_v1, &diags);
    if (r != LNV_OK) goto fail;
    lnv_layout_diag_list_destroy(diags);
    diags = NULL;

    /* Optional: verify compiled `.lnvlb` binary loads via the exact same URI entry point. */
    if (bin_uri != NULL) {
        step = "lnv_layout_load_uri(--bin)";
        r = lnv_layout_load_uri(ctx, bin_uri, &ld, &doc_bin, &diags);
        if (r != LNV_OK) goto fail;
        lnv_layout_diag_list_destroy(diags);
        diags = NULL;
    }

    idesc.model = lnv_store_model(store);
    step = "lnv_layout_instantiate";
    r = lnv_layout_instantiate(ui, doc_bin != NULL ? doc_bin : doc_v1, &idesc, &inst);
    if (r != LNV_OK) goto fail;
    step = "first frame";
    r = step_ui(ui, 16 * LNV_NS_PER_MS);
    if (r != LNV_OK) goto fail;

    /* 2. Locate nodes by path, simulate user editing TextField & clicking Play. */
    search_box = lnv_ui_find(ui, (LnvNode){0}, "rootPanel/searchBox");
    play_btn = lnv_ui_find(ui, (LnvNode){0}, "rootPanel/controls/playBtn");
    headline = lnv_ui_find(ui, (LnvNode){0}, "rootPanel/headline");
    if (lnv_node_is_null(search_box) || lnv_node_is_null(play_btn) || lnv_node_is_null(headline)) {
        fprintf(stderr, "layout-demo: searchBox, playBtn or headline not found in demo.lnvl\n");
        goto cleanup;
    }

    step = "lnv_node_focus(searchBox)";
    r = lnv_node_focus(ui, search_box, LNV_FOCUS_PROGRAM);
    if (r != LNV_OK) goto fail;
    step = "lnv_node_set_string(searchBox)";
    r = lnv_node_set_string(ui, search_box, LNV_PROP_TEXT, "Chopin");
    if (r != LNV_OK) goto fail;
    step = "lnv_ui_dispatch(playBtn, CLICK)";
    r = lnv_ui_dispatch(ui, play_btn, LNV_UI_EVENT_CLICK, NULL);
    if (r != LNV_OK) goto fail;
    step = "second frame";
    r = step_ui(ui, 32 * LNV_NS_PER_MS);
    if (r != LNV_OK) goto fail;

    txt = lnv_node_get_string(ui, headline, LNV_PROP_TEXT, NULL);
    printf("v1 headline: %s (clicks=%u)\n", txt != NULL ? txt : "", (unsigned)ds.play_clicks);
    if (ds.play_clicks != 1u || ds.store_errors != 0u || txt == NULL || strcmp(txt, "Tracks: 42 (2:15)") != 0) {
        fprintf(stderr, "layout-demo: expected one click and headline 'Tracks: 42 (2:15)' (store errors: %u)\n",
                (unsigned)ds.store_errors);
        goto cleanup;
    }

    /* 3. Differential hot reload to v2: verify TextField text & focus are preserved! */
    step = "lnv_layout_load_uri(res://demo_v2.lnvl)";
    r = lnv_layout_load_uri(ctx, "res://demo_v2.lnvl", &ld, &doc_v2, &diags);
    if (r != LNV_OK) goto fail;
    lnv_layout_diag_list_destroy(diags);
    diags = NULL;

    memset(&stats, 0, sizeof(stats));
    step = "lnv_layout_apply_patch";
    r = lnv_layout_apply_patch(inst, doc_v2, &stats);
    if (r != LNV_OK) goto fail;
    step = "third frame";
    r = step_ui(ui, 48 * LNV_NS_PER_MS);
    if (r != LNV_OK) goto fail;

    txt = lnv_node_get_string(ui, search_box, LNV_PROP_TEXT, NULL);
    badge = lnv_ui_find(ui, (LnvNode){0}, "rootPanel/controls/statusBadge");
    printf("v2 patch: preserved=%u created=%u destroyed=%u props=%u search='%s'\n",
           (unsigned)stats.nodes_preserved, (unsigned)stats.nodes_created,
           (unsigned)stats.nodes_destroyed, (unsigned)stats.properties_updated,
           txt != NULL ? txt : "");
    if (txt == NULL || strcmp(txt, "Chopin") != 0 || !lnv_node_eq(lnv_ui_focused(ui), search_box) ||
        lnv_node_is_null(badge)) {
        fprintf(stderr, "layout-demo: hot reload lost the search text or focus, or did not add statusBadge\n");
        goto cleanup;
    }
    exit_code = 0;
    goto cleanup;

fail:
    fprintf(stderr, "layout-demo: %s: %s: %s\n", step, lnv_result_name(r), lnv_context_last_error(ctx));
    print_diags(diags);

cleanup:
    lnv_layout_instance_destroy(inst);   /* before lnv_ui_destroy */
    lnv_layout_doc_release(doc_bin);
    lnv_layout_doc_release(doc_v2);
    lnv_layout_doc_release(doc_v1);
    lnv_layout_diag_list_destroy(diags);
    lnv_dir_file_system_destroy(dfs);
    if (ui != NULL) lnv_ui_destroy(ui);
    lnv_store_destroy(store);
    if (lnv_context_live_objects(ctx) != 0u) {
        fprintf(stderr, "layout-demo: %llu objects still alive\n", (unsigned long long)lnv_context_live_objects(ctx));
        exit_code = 1;
    }
    lnv_context_destroy(ctx);
    return exit_code;
}
