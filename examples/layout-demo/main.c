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
    (void)lnv_store_set(ds->store, "elapsed", &v);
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
    (void)lnv_store_set(ds->store, "elapsed", &v);
}

static void step_ui(LnvUi *ui, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.time_ns = t_ns;
    fi.width = 480.0f;
    fi.height = 320.0f;
    fi.content_scale = 1.0f;
    (void)lnv_ui_begin_frame(ui, &fi);
    (void)lnv_ui_update(ui);
}

int main(int argc, char **argv)
{
    const char *res_dir = NULL;
    const char *bin_uri = NULL;
    int i;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvDirFileSystem dfs;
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

    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 1;
    if (lnv_dir_file_system_init(&dfs, res_dir) != LNV_OK) { lnv_context_destroy(ctx); return 2; }
    if (lnv_store_create(ctx, NULL, &store) != LNV_OK) { lnv_context_destroy(ctx); return 3; }

    memset(&val, 0, sizeof(val));
    val.type = LNV_VALUE_INT32;
    val.u.i = 42;
    (void)lnv_store_set(store, "count", &val);
    val.u.i = 125;
    (void)lnv_store_set(store, "elapsed", &val);

    if (lnv_ui_create(ctx, NULL, &ui) != LNV_OK) {
        lnv_store_destroy(store);
        lnv_context_destroy(ctx);
        return 4;
    }
    if (lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) != LNV_OK) return 5;

    memset(&ds, 0, sizeof(ds));
    ds.store = store;
    if (lnv_ui_register_handler(ui, "onPlay", on_play_clicked, &ds) != LNV_OK) return 6;
    if (lnv_ui_register_handler(ui, "onReset", on_reset_clicked, &ds) != LNV_OK) return 7;

    /* 1. Load `.lnvl` text from res:// URI. */
    ld.fs = &dfs.iface;
    if (lnv_layout_load_uri(ctx, "res://demo.lnvl", &ld, &doc_v1, &diags) != LNV_OK) {
        fprintf(stderr, "layout-demo: failed to load res://demo.lnvl (%u diags)\n",
                (unsigned)lnv_layout_diag_count(diags));
        lnv_layout_diag_list_destroy(diags);
        return 8;
    }
    lnv_layout_diag_list_destroy(diags);
    diags = NULL;

    /* Optional: verify compiled `.lnvlb` binary loads via the exact same URI entry point. */
    if (bin_uri != NULL) {
        if (lnv_layout_load_uri(ctx, bin_uri, &ld, &doc_bin, &diags) != LNV_OK) {
            fprintf(stderr, "layout-demo: failed to load binary %s\n", bin_uri);
            lnv_layout_diag_list_destroy(diags);
            return 9;
        }
        lnv_layout_diag_list_destroy(diags);
        diags = NULL;
    }

    idesc.model = lnv_store_model(store);
    if (lnv_layout_instantiate(ui, doc_bin != NULL ? doc_bin : doc_v1, &idesc, &inst) != LNV_OK) return 10;
    step_ui(ui, 16 * LNV_NS_PER_MS);

    /* 2. Locate nodes by path, simulate user editing TextField & clicking Play. */
    search_box = lnv_ui_find(ui, (LnvNode){0}, "rootPanel/searchBox");
    play_btn = lnv_ui_find(ui, (LnvNode){0}, "rootPanel/controls/playBtn");
    headline = lnv_ui_find(ui, (LnvNode){0}, "rootPanel/headline");
    if (lnv_node_is_null(search_box) || lnv_node_is_null(play_btn) || lnv_node_is_null(headline)) return 11;

    (void)lnv_node_focus(ui, search_box, LNV_FOCUS_PROGRAM);
    (void)lnv_node_set_string(ui, search_box, LNV_PROP_TEXT, "Chopin");
    (void)lnv_ui_dispatch(ui, play_btn, LNV_UI_EVENT_CLICK, NULL);
    step_ui(ui, 32 * LNV_NS_PER_MS);

    txt = lnv_node_get_string(ui, headline, LNV_PROP_TEXT, NULL);
    printf("v1 headline: %s (clicks=%u)\n", txt != NULL ? txt : "", (unsigned)ds.play_clicks);
    if (ds.play_clicks != 1u || txt == NULL || strcmp(txt, "Tracks: 42 (2:15)") != 0) return 12;

    /* 3. Differential hot reload to v2: verify TextField text & focus are preserved! */
    if (lnv_layout_load_uri(ctx, "res://demo_v2.lnvl", &ld, &doc_v2, &diags) != LNV_OK) {
        lnv_layout_diag_list_destroy(diags);
        return 13;
    }
    lnv_layout_diag_list_destroy(diags);
    diags = NULL;

    memset(&stats, 0, sizeof(stats));
    if (lnv_layout_apply_patch(inst, doc_v2, &stats) != LNV_OK) return 14;
    step_ui(ui, 48 * LNV_NS_PER_MS);

    txt = lnv_node_get_string(ui, search_box, LNV_PROP_TEXT, NULL);
    badge = lnv_ui_find(ui, (LnvNode){0}, "rootPanel/controls/statusBadge");
    printf("v2 patch: preserved=%u created=%u destroyed=%u props=%u search='%s'\n",
           (unsigned)stats.nodes_preserved, (unsigned)stats.nodes_created,
           (unsigned)stats.nodes_destroyed, (unsigned)stats.properties_updated,
           txt != NULL ? txt : "");
    if (txt == NULL || strcmp(txt, "Chopin") != 0) return 15;
    if (!lnv_node_eq(lnv_ui_focused(ui), search_box)) return 16;
    if (lnv_node_is_null(badge)) return 17;

    lnv_layout_instance_destroy(inst);
    lnv_layout_doc_release(doc_bin);
    lnv_layout_doc_release(doc_v2);
    lnv_layout_doc_release(doc_v1);
    lnv_ui_destroy(ui);
    lnv_store_destroy(store);
    if (lnv_context_live_objects(ctx) != 0u) return 18;
    lnv_context_destroy(ctx);
    return 0;
}
