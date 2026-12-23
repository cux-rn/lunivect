/*
 * Lunivect UI benchmark B-LIST-1M: 1,000,000-row virtualized ListView (fixed & variable extent, and as a grid of tiles)
 * steady-state scrollbar drag + inertial scroll frame time, heap allocations & live memory delta
 * (T3-UI-03, RFC-0014 §3 / §6, 02-benchmark-spec B-LIST-1M).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct ListBenchAllocStats {
    uint64_t allocs;
    uint64_t reallocs;
    uint64_t frees;
    int64_t live_bytes;
    int64_t peak_bytes;
} ListBenchAllocStats;

static void *lb_alloc(void *user, size_t size, size_t align)
{
    ListBenchAllocStats *s = (ListBenchAllocStats *)user;
    void *p = lnv_alloc(lnv_default_allocator(), size, align);
    if (p != NULL) {
        s->allocs++;
        s->live_bytes += (int64_t)size;
        if (s->live_bytes > s->peak_bytes) s->peak_bytes = s->live_bytes;
    }
    return p;
}

static void *lb_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    ListBenchAllocStats *s = (ListBenchAllocStats *)user;
    void *p = lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
    if (p != NULL) {
        s->reallocs++;
        s->live_bytes += (int64_t)new_size - (int64_t)old_size;
        if (s->live_bytes > s->peak_bytes) s->peak_bytes = s->live_bytes;
    }
    return p;
}

static void lb_free(void *user, void *ptr, size_t size, size_t align)
{
    ListBenchAllocStats *s = (ListBenchAllocStats *)user;
    if (ptr != NULL) {
        s->frees++;
        s->live_bytes -= (int64_t)size;
    }
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

typedef struct Synthetic1MModel {
    LnvListModel base;
    uint32_t count;
} Synthetic1MModel;

static uint32_t s1m_count(const LnvListModel *m)
{
    return ((const Synthetic1MModel *)m)->count;
}

static uint64_t s1m_key(const LnvListModel *m, uint32_t index)
{
    LNV_UNUSED(m);
    return (uint64_t)index + 1u;
}

static uint32_t s1m_index_of_key(const LnvListModel *m, uint64_t key)
{
    const Synthetic1MModel *sm = (const Synthetic1MModel *)m;
    if (key == 0u || key > (uint64_t)sm->count) return LNV_LIST_NO_INDEX;
    return (uint32_t)(key - 1u);
}

static LnvResult s1m_subscribe(LnvListModel *m, LnvListModelChangedFn cb, void *user, uint64_t *out_token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(cb);
    LNV_UNUSED(user);
    if (out_token != NULL) *out_token = 1u;
    return LNV_OK;
}

static void s1m_unsubscribe(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(token);
}

static const LnvListModelVtbl g_s1m_vtbl = {
    (uint32_t)sizeof(LnvListModelVtbl),
    s1m_count,
    s1m_key,
    NULL,
    s1m_index_of_key,
    s1m_subscribe,
    s1m_unsubscribe,
};

typedef struct BenchDelegateCtx {
    bool variable_heights;
    uint64_t creates;
    uint64_t binds;
} BenchDelegateCtx;

static LnvResult bench_create_item(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    BenchDelegateCtx *dc = (BenchDelegateCtx *)user;
    LnvNode row, badge, bar;
    LnvValue v;
    LnvResult r;
    LNV_UNUSED(view_type);

    r = lnv_node_create(ui, LNV_WIDGET_ROW, &row);
    if (r != LNV_OK) return r;
    (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_LENGTH;
    v.u.length = lnv_length_dp(28.0f);
    (void)lnv_node_set(ui, row, LNV_PROP_HEIGHT, &v);

    r = lnv_node_create(ui, LNV_WIDGET_STACK, &badge);
    if (r != LNV_OK) {
        lnv_node_destroy(ui, row);
        return r;
    }
    v.u.length = lnv_length_dp(18.0f);
    (void)lnv_node_set(ui, badge, LNV_PROP_WIDTH, &v);
    (void)lnv_node_set(ui, badge, LNV_PROP_HEIGHT, &v);
    (void)lnv_node_append(ui, row, badge);

    r = lnv_node_create(ui, LNV_WIDGET_STACK, &bar);
    if (r != LNV_OK) {
        lnv_node_destroy(ui, row);
        return r;
    }
    v.u.length = lnv_length(1.0f, LNV_UNIT_FILL);
    (void)lnv_node_set(ui, bar, LNV_PROP_WIDTH, &v);
    v.u.length = lnv_length_dp(12.0f);
    (void)lnv_node_set(ui, bar, LNV_PROP_HEIGHT, &v);
    (void)lnv_node_append(ui, row, bar);

    dc->creates++;
    *out_node = row;
    return LNV_OK;
}

static void bench_bind_item(LnvUi *ui, LnvNode item, const LnvListModel *model, uint32_t index, void *user)
{
    BenchDelegateCtx *dc = (BenchDelegateCtx *)user;
    LnvNode first;
    LNV_UNUSED(model);
    dc->binds++;
    if (dc->variable_heights) {
        LnvValue hv;
        memset(&hv, 0, sizeof(hv));
        hv.type = LNV_VALUE_LENGTH;
        hv.u.length = lnv_length_dp(24.0f + (float)(index % 5u) * 10.0f);
        (void)lnv_node_set(ui, item, LNV_PROP_HEIGHT, &hv);
    }
    first = lnv_node_first_child(ui, item);
    if (first.id != 0u) {
        LnvValue cv;
        memset(&cv, 0, sizeof(cv));
        cv.type = LNV_VALUE_BRUSH;
        cv.u.brush = lnv_paint_solid(lnv_color8((uint8_t)(40u + (index * 17u) % 180u),
                                                (uint8_t)(80u + (index * 29u) % 140u), 210u, 255u));
        (void)lnv_node_set(ui, first, LNV_PROP_BACKGROUND, &cv);
    }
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

static LnvResult step_frame(LnvUi *ui, int64_t now_ns)
{
    LnvUiFrameInfo fi;
    LnvResult r;
    memset(&fi, 0, sizeof(fi));
    fi.size = (uint32_t)sizeof(fi);
    fi.time_ns = now_ns;
    fi.width = 1280.0f;
    fi.height = 720.0f;
    fi.content_scale = 1.0f;
    r = lnv_ui_begin_frame(ui, &fi);
    if (r != LNV_OK) return r;
    return lnv_ui_update(ui);
}

static int run_mode(const char *mode_name, bool variable_heights, bool tiles, uint32_t rows, uint32_t warmup, uint32_t frames,
                    FILE *csv_fp)
{
    ListBenchAllocStats st;
    LnvAllocator al;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui = NULL;
    LnvNode lv = {0u};
    Synthetic1MModel model;
    BenchDelegateCtx dc;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    double *ms = NULL;
    uint32_t i, max_children = 0u;
    uint64_t total_steady_allocs = 0u;
    int64_t base_live_bytes = 0, end_live_bytes = 0;
    int64_t now_ns = 16000000LL;
    double sum = 0.0;

    memset(&st, 0, sizeof(st));
    al = lnv_allocator_init();
    al.alloc = lb_alloc;
    al.realloc = lb_realloc;
    al.free = lb_free;
    al.user = &st;
    cd.allocator = &al;

    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 1;
    if (lnv_ui_create(ctx, NULL, &ui) != LNV_OK) return 1;
    if (lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) != LNV_OK) {
        return 1;
    }

    if (lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) != LNV_OK) return 1;
    if (lnv_node_append(ui, lnv_ui_root(ui), lv) != LNV_OK) return 1;
    if (tiles) { /* covers of at least 160 with two lines of text: 7 in a row */
        (void)lnv_node_set_float(ui, lv, LNV_PROP_MIN_TILE_EXTENT, 160.0f);
        (void)lnv_node_set_float(ui, lv, LNV_PROP_CROSS_GAP, 16.0f);
        (void)lnv_node_set_float(ui, lv, LNV_PROP_GAP, 16.0f);
        (void)lnv_node_set_float(ui, lv, LNV_PROP_TILE_ASPECT, 1.0f);
        (void)lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 40.0f);
    } else if (variable_heights) {
        (void)lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 0.0f);
        (void)lnv_node_set_float(ui, lv, LNV_PROP_ESTIMATED_ITEM_EXTENT, 32.0f);
    } else {
        (void)lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 28.0f);
    }

    memset(&model, 0, sizeof(model));
    model.base.vtbl = &g_s1m_vtbl;
    model.count = rows;

    memset(&dc, 0, sizeof(dc));
    dc.variable_heights = variable_heights;
    del.create_item = bench_create_item;
    del.bind_item = bench_bind_item;
    del.user = &dc;

    if (lnv_list_view_set_delegate(ui, lv, &del) != LNV_OK) return 1;
    if (lnv_list_view_set_model(ui, lv, &model.base) != LNV_OK) return 1;

    /* Initial layout + warmup scroll through the middle (fills both leading & trailing overscan pools + Fenwick). */
    if (lnv_list_view_scroll_to_index(ui, lv, rows / 2u, LNV_LIST_SCROLL_CENTER, false) != LNV_OK) return 1;
    if (step_frame(ui, now_ns) != LNV_OK) return 1;
    now_ns += 16000000LL;
    for (i = 0u; i < warmup; ++i) {
        LnvEvent we;
        memset(&we, 0, sizeof(we));
        we.type = LNV_EVENT_POINTER_WHEEL;
        we.timestamp_ns = now_ns;
        we.u.pointer.x = 640.0f;
        we.u.pointer.y = 360.0f;
        we.u.pointer.wheel_y = -2.5f;
        if (lnv_ui_push_event(ui, &we) != LNV_OK) return 1;
        if (step_frame(ui, now_ns) != LNV_OK) return 1;
        now_ns += 16000000LL;
    }
    if (lnv_list_view_scroll_to_index(ui, lv, 0u, LNV_LIST_SCROLL_START, false) != LNV_OK) return 1;
    if (step_frame(ui, now_ns) != LNV_OK) return 1;
    now_ns += 16000000LL;

    ms = (double *)malloc((size_t)frames * sizeof(double));
    if (ms == NULL) return 1;

    base_live_bytes = st.live_bytes;

    /* Measured frames: deterministic mix of inertial wheel scrolling & large scrollbar-drag jumps across 1M rows. */
    for (i = 0u; i < frames; ++i) {
        uint64_t a0 = st.allocs + st.reallocs;
        int64_t t0, t1;
        uint32_t realized;
        double frame_ms;

        if ((i % 25u) == 0u) {
            /* Simulated scrollbar thumb jump across the 1,000,000-row span. */
            uint32_t quarter = (i / 25u) % 5u;
            uint32_t target = (quarter == 4u) ? (rows > 0u ? rows - 1u : 0u) : (uint32_t)(((uint64_t)rows * quarter) / 4u);
            t0 = lnv_time_now_ns();
            if (lnv_list_view_scroll_to_index(ui, lv, target, LNV_LIST_SCROLL_START, false) != LNV_OK) {
                free(ms);
                return 1;
            }
            if (step_frame(ui, now_ns) != LNV_OK) {
                free(ms);
                return 1;
            }
            t1 = lnv_time_now_ns();
        } else {
            /* Simulated inertial scroll step (wheel event + update). */
            LnvEvent we;
            memset(&we, 0, sizeof(we));
            we.type = LNV_EVENT_POINTER_WHEEL;
            we.timestamp_ns = now_ns;
            we.u.pointer.x = 640.0f;
            we.u.pointer.y = 360.0f;
            we.u.pointer.wheel_y = -2.5f;
            t0 = lnv_time_now_ns();
            if (lnv_ui_push_event(ui, &we) != LNV_OK) {
                free(ms);
                return 1;
            }
            if (step_frame(ui, now_ns) != LNV_OK) {
                free(ms);
                return 1;
            }
            t1 = lnv_time_now_ns();
        }

        frame_ms = (double)(t1 - t0) / 1e6;
        ms[i] = frame_ms;
        sum += frame_ms;
        {
            uint64_t da = (st.allocs + st.reallocs) - a0;
            total_steady_allocs += da;
            realized = lnv_node_child_count(ui, lv);
            if (realized > max_children) max_children = realized;
            if (csv_fp != NULL) {
                fprintf(csv_fp, "%s,%u,%.6f,%llu,%lld,%u\n", mode_name, (unsigned)i, frame_ms,
                        (unsigned long long)da, (long long)st.live_bytes, (unsigned)realized);
            }
        }
        now_ns += 16000000LL;
    }

    end_live_bytes = st.live_bytes;
    qsort(ms, frames, sizeof(double), cmp_double);

    printf("bench-list-1m: mode=%s rows=%u frames=%u mean_ms=%.4f p50_ms=%.4f p95_ms=%.4f p99_ms=%.4f "
           "max_ms=%.4f steady_allocs=%llu live_bytes=%lld live_delta_bytes=%lld peak_bytes=%lld "
           "max_realized=%u creates=%llu binds=%llu\n",
           mode_name, (unsigned)rows, (unsigned)frames, sum / (double)frames, percentile(ms, frames, 0.50),
           percentile(ms, frames, 0.95), percentile(ms, frames, 0.99), ms[frames - 1u],
           (unsigned long long)total_steady_allocs, (long long)end_live_bytes,
           (long long)(end_live_bytes - base_live_bytes), (long long)st.peak_bytes, (unsigned)max_children,
           (unsigned long long)dc.creates, (unsigned long long)dc.binds);

    free(ms);
    (void)lnv_list_view_set_model(ui, lv, NULL);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    return (st.live_bytes == 0) ? 0 : 2;
}

int main(int argc, char **argv)
{
    uint32_t rows = 1000000u;
    uint32_t warmup = 20u;
    uint32_t frames = 200u;
    const char *csv_path = NULL;
    const char *mode = "all"; /* fixed, variable, tiles, both (the first two), all */
    FILE *csv_fp = NULL;
    int i, rc = 0;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--rows") == 0 && i + 1 < argc) rows = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) warmup = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) csv_path = argv[++i];
        else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) mode = argv[++i];
    }
    if (rows == 0u) rows = 1u;
    if (warmup == 0u) warmup = 1u;
    if (frames == 0u) frames = 1u;

    if (csv_path != NULL) {
        csv_fp = fopen(csv_path, "w");
        if (csv_fp == NULL) {
            fprintf(stderr, "bench-list-1m: cannot open csv '%s'\n", csv_path);
            return 1;
        }
        fprintf(csv_fp, "mode,frame,frame_ms,alloc_delta,live_bytes,realized_children\n");
    }

    if (strcmp(mode, "fixed") == 0 || strcmp(mode, "both") == 0 || strcmp(mode, "all") == 0) {
        rc = run_mode("fixed", false, false, rows, warmup, frames, csv_fp);
    }
    if (rc == 0 && (strcmp(mode, "variable") == 0 || strcmp(mode, "both") == 0 || strcmp(mode, "all") == 0)) {
        rc = run_mode("variable", true, false, rows, warmup, frames, csv_fp);
    }
    if (rc == 0 && (strcmp(mode, "tiles") == 0 || strcmp(mode, "all") == 0)) {
        rc = run_mode("tiles", false, true, rows, warmup, frames, csv_fp);
    }
    if (csv_fp != NULL) fclose(csv_fp);
    return rc;
}
