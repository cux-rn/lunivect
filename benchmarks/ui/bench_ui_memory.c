/*
 * Lunivect UI 10,000-node memory footprint & steady-state style-switch benchmark
 * (T2-UI-01, RFC-0011 §4.3 / §8 / §14).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct BenchAllocStats {
    uint64_t allocs;
    uint64_t reallocs;
    uint64_t frees;
    uint64_t live_bytes;
    uint64_t peak_bytes;
} BenchAllocStats;

static void *ba_alloc(void *user, size_t size, size_t align)
{
    BenchAllocStats *s = (BenchAllocStats *)user;
    void *p = lnv_alloc(lnv_default_allocator(), size, align);
    if (p != NULL) {
        s->allocs++;
        s->live_bytes += size;
        if (s->live_bytes > s->peak_bytes) s->peak_bytes = s->live_bytes;
    }
    return p;
}

static void *ba_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    BenchAllocStats *s = (BenchAllocStats *)user;
    void *p = lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
    if (p != NULL) {
        s->reallocs++;
        s->live_bytes = s->live_bytes - old_size + new_size;
        if (s->live_bytes > s->peak_bytes) s->peak_bytes = s->live_bytes;
    }
    return p;
}

static void ba_free(void *user, void *ptr, size_t size, size_t align)
{
    BenchAllocStats *s = (BenchAllocStats *)user;
    if (ptr != NULL) {
        s->frees++;
        s->live_bytes -= size;
    }
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

static int run_tree_bench(uint32_t node_count, bool with_local_overrides, double *out_avg_bytes)
{
    BenchAllocStats st;
    LnvAllocator al;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvWidgetClassId row_id = 0u, col_id = 0u, text_id = 0u, btn_id = 0u;
    LnvWidgetClassDesc wd;
    LnvNode root;
    uint64_t before_bytes, after_bytes, delta_bytes;
    uint32_t cols, per_row, i, j, created = 0u;
    double avg;

    memset(&st, 0, sizeof(st));
    memset(&al, 0, sizeof(al));
    al.alloc = ba_alloc;
    al.realloc = ba_realloc;
    al.free = ba_free;
    al.user = &st;
    cd.allocator = &al;

    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 1;
    if (lnv_ui_create(ctx, NULL, &ui) != LNV_OK) return 1;

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.base = "Control";
    wd.content = LNV_CONTENT_MULTIPLE;
    wd.name = "Row";
    if (lnv_ui_register_widget(ui, &wd, &row_id) != LNV_OK) return 1;
    wd.name = "Column";
    if (lnv_ui_register_widget(ui, &wd, &col_id) != LNV_OK) return 1;
    wd.content = LNV_CONTENT_NONE;
    wd.name = "Text";
    if (lnv_ui_register_widget(ui, &wd, &text_id) != LNV_OK) return 1;
    wd.content = LNV_CONTENT_SINGLE;
    wd.focusable = true;
    wd.name = "Button";
    if (lnv_ui_register_widget(ui, &wd, &btn_id) != LNV_OK) return 1;

    root = lnv_ui_root(ui);
    (void)lnv_node_set_float(ui, root, LNV_PROP_FONT_SIZE, 15.0f);
    (void)lnv_node_set_color(ui, root, LNV_PROP_FOREGROUND, lnv_color8(24u, 28u, 36u, 255u));
    (void)lnv_node_set_string(ui, root, LNV_PROP_FONT_FAMILY, "Inter");
    (void)lnv_node_set_string(ui, root, LNV_PROP_LANG, "zh-CN");
    (void)lnv_node_set_enum(ui, root, LNV_PROP_DIRECTION, 1u);
    if (lnv_ui_update(ui) != LNV_OK) return 1;

    before_bytes = st.live_bytes;
    per_row = 48u;
    cols = node_count / (per_row + 2u);
    if (cols == 0u) cols = 1u;

    for (i = 0u; i < cols && created < node_count; ++i) {
        LnvNode col = {0u}, row = {0u};
        if (lnv_node_create(ui, col_id, &col) != LNV_OK) return 1;
        if (lnv_node_append(ui, root, col) != LNV_OK) return 1;
        created++;
        if (created >= node_count) break;
        if (lnv_node_create(ui, row_id, &row) != LNV_OK) return 1;
        if (lnv_node_append(ui, col, row) != LNV_OK) return 1;
        created++;
        for (j = 0u; j < per_row && created < node_count; ++j) {
            LnvNode leaf = {0u};
            LnvWidgetClassId cid = (j & 1u) == 0u ? text_id : btn_id;
            if (lnv_node_create(ui, cid, &leaf) != LNV_OK) return 1;
            if (cid == btn_id && (j & 2u) != 0u) {
                if (lnv_node_add_class(ui, leaf, "primary") != LNV_OK) return 1;
            }
            if (with_local_overrides && (j % 5u == 0u)) {
                (void)lnv_node_set_length(ui, leaf, LNV_PROP_WIDTH, lnv_length_dp(120.0f));
            }
            if (lnv_node_append(ui, row, leaf) != LNV_OK) return 1;
            created++;
        }
    }
    if (lnv_ui_update(ui) != LNV_OK) return 1;

    after_bytes = st.live_bytes;
    delta_bytes = after_bytes - before_bytes;
    avg = (double)delta_bytes / (double)created;
    *out_avg_bytes = avg;

    printf("scenario=%s nodes=%u total_live_bytes=%llu delta_bytes=%llu avg_bytes_per_node=%.2f peak_bytes=%llu\n",
           with_local_overrides ? "themed_20pct_local" : "themed_builtin_light",
           (unsigned)created, (unsigned long long)after_bytes, (unsigned long long)delta_bytes, avg,
           (unsigned long long)st.peak_bytes);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    return avg <= 512.0 ? 0 : 2;
}

int main(int argc, char **argv)
{
    uint32_t nodes = 10000u;
    double avg_themed = 0.0, avg_local = 0.0;
    int i, rc;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--nodes") == 0 && i + 1 < argc) {
            long n = strtol(argv[++i], NULL, 10);
            if (n > 0 && n <= 100000) nodes = (uint32_t)n;
        }
    }

    rc = run_tree_bench(nodes, false, &avg_themed);
    if (rc != 0) return rc;
    rc = run_tree_bench(nodes, true, &avg_local);
    return rc;
}
