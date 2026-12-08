/*
 * Lunivect UI layout benchmark: 1,000-node full relayout & 1,000-row ScrollView scroll-frame relayout
 * (T2-UI-01 PR 3, 01-budget <= 2 ms target).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct BenchAllocStats {
    uint64_t allocs;
    uint64_t reallocs;
    uint64_t frees;
} BenchAllocStats;

static void *la_alloc(void *user, size_t size, size_t align)
{
    BenchAllocStats *s = (BenchAllocStats *)user;
    void *p = lnv_alloc(lnv_default_allocator(), size, align);
    if (p != NULL) s->allocs++;
    return p;
}

static void *la_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    BenchAllocStats *s = (BenchAllocStats *)user;
    void *p = lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
    if (p != NULL) s->reallocs++;
    return p;
}

static void la_free(void *user, void *ptr, size_t size, size_t align)
{
    BenchAllocStats *s = (BenchAllocStats *)user;
    if (ptr != NULL) s->frees++;
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

static int cmp_double(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da > db) - (da < db);
}

static double percentile(const double *sorted, uint32_t n, double p)
{
    double idx;
    uint32_t lo, hi;
    if (n == 0u) return 0.0;
    idx = p * (double)(n - 1u);
    lo = (uint32_t)idx;
    hi = lo + 1u < n ? lo + 1u : n - 1u;
    return sorted[lo] + (sorted[hi] - sorted[lo]) * (idx - (double)lo);
}

static LnvValue v_dp(float x)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_LENGTH;
    v.u.length = lnv_length_dp(x);
    return v;
}

static LnvValue v_fill(float w)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_LENGTH;
    v.u.length = lnv_length(w, LNV_UNIT_FILL);
    return v;
}

static LnvValue v_f(float x)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = x;
    return v;
}

static LnvValue v_i(int32_t x)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_INT32;
    v.u.i = x;
    return v;
}

static void print_stats(const char *scenario, uint32_t nodes, uint32_t frames, double *ms, const BenchAllocStats *st)
{
    double sum = 0.0;
    uint32_t i;
    qsort(ms, frames, sizeof(double), cmp_double);
    for (i = 0u; i < frames; ++i) sum += ms[i];
    printf("scenario=%s nodes=%u frames=%u mean_ms=%.4f p50_ms=%.4f p95_ms=%.4f p99_ms=%.4f min_ms=%.4f max_ms=%.4f "
           "steady_allocs=%llu steady_reallocs=%llu steady_frees=%llu\n",
           scenario, (unsigned)nodes, (unsigned)frames, sum / (double)frames, percentile(ms, frames, 0.50),
           percentile(ms, frames, 0.95), percentile(ms, frames, 0.99), ms[0], ms[frames - 1u],
           (unsigned long long)st->allocs, (unsigned long long)st->reallocs, (unsigned long long)st->frees);
}

/* Scenario 1: 1,000-node mixed layout tree (Column -> 100 Rows/Grids -> 9 children each), full viewport resize relayout. */
static int bench_full_relayout_1000(uint32_t warmup, uint32_t frames)
{
    BenchAllocStats st;
    LnvAllocator al;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvNode root, main_col;
    LnvGridTrack gcols[3];
    LnvValue v;
    uint32_t created = 1u, r, c, i;
    double *ms = NULL;

    memset(&st, 0, sizeof(st));
    memset(&al, 0, sizeof(al));
    al.alloc = la_alloc;
    al.realloc = la_realloc;
    al.free = la_free;
    al.user = &st;
    cd.allocator = &al;

    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 1;
    if (lnv_ui_create(ctx, NULL, &ui) != LNV_OK) return 1;
    if (lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) != LNV_OK) return 1;

    memset(gcols, 0, sizeof(gcols));
    gcols[0].size = lnv_length_dp(80.0f);
    gcols[0].max_size = INFINITY;
    gcols[1].size = lnv_length(1.0f, LNV_UNIT_FILL);
    gcols[1].max_size = INFINITY;
    gcols[2].size = lnv_length(2.0f, LNV_UNIT_FILL);
    gcols[2].max_size = INFINITY;

    root = lnv_ui_root(ui);
    if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &main_col) != LNV_OK) return 1;
    v = v_f(4.0f);
    if (lnv_node_set(ui, main_col, LNV_PROP_GAP, &v) != LNV_OK) return 1;
    if (lnv_node_append(ui, root, main_col) != LNV_OK) return 1;
    created++;

    /* 99 groups * 10 nodes + 8 extra = 1,000 nodes total (including root + main_col). */
    for (r = 0u; r < 100u && created < 1000u; ++r) {
        LnvNode grp;
        bool is_grid = (r % 4u) == 0u;
        if (lnv_node_create(ui, is_grid ? LNV_WIDGET_GRID : LNV_WIDGET_ROW, &grp) != LNV_OK) return 1;
        if (is_grid) {
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_TRACKS;
            v.u.tracks.items = gcols;
            v.u.tracks.count = 3u;
            if (lnv_node_set(ui, grp, LNV_PROP_COLUMNS, &v) != LNV_OK) return 1;
            v = v_f(6.0f);
            if (lnv_node_set(ui, grp, LNV_PROP_COLUMN_GAP, &v) != LNV_OK) return 1;
        } else {
            v = v_f(6.0f);
            if (lnv_node_set(ui, grp, LNV_PROP_GAP, &v) != LNV_OK) return 1;
        }
        v = v_dp(28.0f);
        if (lnv_node_set(ui, grp, LNV_PROP_HEIGHT, &v) != LNV_OK) return 1;
        if (lnv_node_append(ui, main_col, grp) != LNV_OK) return 1;
        created++;

        for (c = 0u; c < 9u && created < 1000u; ++c) {
            LnvNode cell;
            if (lnv_node_create(ui, LNV_WIDGET_STACK, &cell) != LNV_OK) return 1;
            if (lnv_node_append(ui, grp, cell) != LNV_OK) return 1;
            created++;
            if (is_grid) {
                v = v_i((int32_t)(c % 3u));
                if (lnv_node_set(ui, cell, LNV_PROP_GRID_COLUMN, &v) != LNV_OK) return 1;
            } else if ((c % 3u) == 0u) {
                v = v_fill(1.0f);
                if (lnv_node_set(ui, cell, LNV_PROP_WIDTH, &v) != LNV_OK) return 1;
            } else {
                v = v_dp(60.0f);
                if (lnv_node_set(ui, cell, LNV_PROP_WIDTH, &v) != LNV_OK) return 1;
            }
            v = v_dp(24.0f);
            if (lnv_node_set(ui, cell, LNV_PROP_HEIGHT, &v) != LNV_OK) return 1;
        }
    }

    ms = (double *)malloc((size_t)frames * sizeof(double));
    if (ms == NULL) return 1;

    /* Warmup (end at 1280.0 so frame 0 of timed loop ALWAYS changes width to 1304.0). */
    for (i = 0u; i < warmup; ++i) {
        LnvUiFrameInfo fi;
        memset(&fi, 0, sizeof(fi));
        fi.size = (uint32_t)sizeof(fi);
        fi.time_ns = (int64_t)(i + 1u) * 16000000LL;
        fi.width = (i + 1u == warmup) ? 1280.0f : (1280.0f + (float)((i & 1u) ? 24.0f : 0.0f));
        fi.height = 720.0f;
        fi.content_scale = 1.5f;
        if (lnv_ui_begin_frame(ui, &fi) != LNV_OK) return 1;
        if (lnv_ui_update(ui) != LNV_OK) return 1;
    }

    st.allocs = 0u;
    st.reallocs = 0u;
    st.frees = 0u;
    for (i = 0u; i < frames; ++i) {
        LnvUiFrameInfo fi;
        int64_t t0, t1;
        memset(&fi, 0, sizeof(fi));
        fi.size = (uint32_t)sizeof(fi);
        fi.time_ns = (int64_t)(warmup + i + 1u) * 16000000LL;
        fi.width = (i & 1u) ? 1280.0f : 1304.0f;
        fi.height = 720.0f;
        fi.content_scale = 1.5f;
        t0 = lnv_time_now_ns();
        if (lnv_ui_begin_frame(ui, &fi) != LNV_OK) return 1;
        if (lnv_ui_update(ui) != LNV_OK) return 1;
        t1 = lnv_time_now_ns();
        ms[i] = (double)(t1 - t0) / 1e6;
    }

    {
        bool zero_alloc = (st.allocs == 0u && st.reallocs == 0u && st.frees == 0u);
        print_stats("full_relayout_1000", created, frames, ms, &st);
        free(ms);
        lnv_ui_destroy(ui);
        lnv_context_destroy(ctx);
        return zero_alloc ? 0 : 1;
    }
}

/* Scenario 2: ScrollView with 1,000-row Column (01-budget R-04 list), scrolling each frame. */
static int bench_scroll_frame_1000(uint32_t warmup, uint32_t frames)
{
    BenchAllocStats st;
    LnvAllocator al;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvNode root, sv, col;
    LnvValue v;
    uint32_t created = 1u, i;
    double *ms = NULL;

    memset(&st, 0, sizeof(st));
    memset(&al, 0, sizeof(al));
    al.alloc = la_alloc;
    al.realloc = la_realloc;
    al.free = la_free;
    al.user = &st;
    cd.allocator = &al;

    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 1;
    if (lnv_ui_create(ctx, NULL, &ui) != LNV_OK) return 1;
    if (lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) != LNV_OK) return 1;

    root = lnv_ui_root(ui);
    if (lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) != LNV_OK) return 1;
    if (lnv_node_append(ui, root, sv) != LNV_OK) return 1;
    created++;

    if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) != LNV_OK) return 1;
    v = v_f(2.0f);
    if (lnv_node_set(ui, col, LNV_PROP_GAP, &v) != LNV_OK) return 1;
    if (lnv_node_append(ui, sv, col) != LNV_OK) return 1;
    created++;

    for (i = 0u; i < 1000u; ++i) {
        LnvNode row;
        if (lnv_node_create(ui, LNV_WIDGET_STACK, &row) != LNV_OK) return 1;
        v = v_dp(32.0f);
        if (lnv_node_set(ui, row, LNV_PROP_HEIGHT, &v) != LNV_OK) return 1;
        if (lnv_node_append(ui, col, row) != LNV_OK) return 1;
        created++;
    }

    ms = (double *)malloc((size_t)frames * sizeof(double));
    if (ms == NULL) return 1;

    /* Warmup */
    for (i = 0u; i < warmup; ++i) {
        LnvUiFrameInfo fi;
        memset(&fi, 0, sizeof(fi));
        fi.size = (uint32_t)sizeof(fi);
        fi.time_ns = (int64_t)(i + 1u) * 16000000LL;
        fi.width = 1280.0f;
        fi.height = 720.0f;
        fi.content_scale = 1.5f;
        if (i > 0u) {
            if (lnv_scroll_view_scroll_to(ui, sv, lnv_vec2(0.0f, (float)(i * 20u)), false) != LNV_OK) return 1;
        }
        if (lnv_ui_begin_frame(ui, &fi) != LNV_OK) return 1;
        if (lnv_ui_update(ui) != LNV_OK) return 1;
    }

    st.allocs = 0u;
    st.reallocs = 0u;
    st.frees = 0u;
    for (i = 0u; i < frames; ++i) {
        LnvUiFrameInfo fi;
        int64_t t0, t1;
        memset(&fi, 0, sizeof(fi));
        fi.size = (uint32_t)sizeof(fi);
        fi.time_ns = (int64_t)(warmup + i + 1u) * 16000000LL;
        fi.width = 1280.0f;
        fi.height = 720.0f;
        fi.content_scale = 1.5f;
        t0 = lnv_time_now_ns();
        if (lnv_scroll_view_scroll_to(ui, sv, lnv_vec2(0.0f, (float)((i % 500u) * 40u)), false) != LNV_OK) return 1;
        if (lnv_ui_begin_frame(ui, &fi) != LNV_OK) return 1;
        if (lnv_ui_update(ui) != LNV_OK) return 1;
        t1 = lnv_time_now_ns();
        ms[i] = (double)(t1 - t0) / 1e6;
    }

    {
        bool zero_alloc = (st.allocs == 0u && st.reallocs == 0u && st.frees == 0u);
        print_stats("scroll_frame_1000", created, frames, ms, &st);
        free(ms);
        lnv_ui_destroy(ui);
        lnv_context_destroy(ctx);
        return zero_alloc ? 0 : 1;
    }
}

int main(int argc, char **argv)
{
    uint32_t warmup = 10u, frames = 200u;
    int i;
    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) warmup = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = (uint32_t)strtoul(argv[++i], NULL, 10);
    }
    if (frames == 0u) frames = 1u;
    if (bench_full_relayout_1000(warmup, frames) != 0) return 1;
    if (bench_scroll_frame_1000(warmup, frames) != 0) return 1;
    return 0;
}
