/*
 * Lunivect UI - ListView virtualized scrollable list & LnvListModel support (T3-UI-03, RFC-0014 §2–§3).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define LNV_WLV_PENDING_CAP 256u
#define LNV_WLV_KEY_CACHE_CAP 4096u
#define LNV_WLV_ITEMS_AHEAD 2048u   /* no items for the overscan beyond this many */
#define LNV_WLV_ITEMS_MAX 8192u     /* nor for what is in view beyond this many, however small they are */
#define LNV_WLV_MAX_COLS 1024u

typedef struct LnvUiListActive_ {
    uint32_t index;
    uint64_t key;
    uint32_t view_type;
    LnvNode node;
    float extent;
    bool keep;
    bool pending_recycle;
    bool pending_rebind;
    bool mot_kept;
    bool mot_moved;
    bool mot_from_reset;
} LnvUiListActive_;

typedef struct LnvUiListPoolBucket_ {
    uint32_t view_type;
    LnvVec nodes; /* LnvNode (detached) */
} LnvUiListPoolBucket_;

/* How the items are laid out: `cols` of them in a row, which for a plain list is one. */
typedef struct LnvUiListGeo_ {
    bool grid;        /* minTileExtent is set */
    uint32_t cols;    /* 0: not laid out yet */
    double fixed;     /* extent of a row; 0: as high as the highest of its items turns out to be */
    double est;       /* extent of a row that has not been measured */
    double gap;       /* between rows */
    double tile;      /* extent of an item across the list */
    double cross_gap; /* between the items of a row */
} LnvUiListGeo_;

typedef struct LnvUiListViewState_ {
    LnvUi *ui;
    LnvNode self_node;

    LnvListModel *model;
    uint64_t model_sub_token;
    bool has_model_sub;
    uint32_t cached_count;

    LnvListViewDelegate delegate;
    bool has_delegate;
    uint32_t delegate_depth; /* > 0 while the rows are in flux or a delegate runs: set_model/set_delegate refuse */

    /* Realized active rows (sorted ascending by index) & per-view-type recycle pools. */
    LnvVec active;     /* LnvUiListActive_ */
    LnvVec active_tmp; /* LnvUiListActive_ (reused scratch, 0 steady-state allocs) */
    LnvVec pools;      /* LnvUiListPoolBucket_ */

    LnvUiListGeo_ laid; /* as of the last layout */

    /* Variable-extent Fenwick tree of the rows (lazy allocated only when they are measured and measured != est). */
    uint32_t fenwick_cols; /* so many items were in each row; with another number, nothing is known about the rows */
    bool fenwick_old;      /* the heights are those of the grid as it is laid out, but not of the next layout */
    uint32_t fenwick_len;
    uint32_t fenwick_cap;
    float *fenwick_delta; /* measured[i] - est */
    float *fenwick_bit;   /* 1-indexed Fenwick tree of fenwick_delta */
    double avg_measured;  /* mean extent of rows measured in the last variable-height pass (KI-354) */

    /* Batched/re-entrant model notifications flushed in lnv_ui_update step 1d. */
    LnvListChange pending[LNV_WLV_PENDING_CAP];
    uint32_t pending_count;
    bool pending_reset;
    bool pending_work;
    bool pending_sel_event;
    bool in_sync_or_flush;
    bool taking_in;  /* a change of the model: the numbers of the rows are neither the old ones nor the new ones */
    bool focus_gone; /* the row of the keyboard was removed, and the next one has taken its place */
    bool needs_rebind_all;
    bool read_anew; /* set when all rows were read from the model: a change it had told of before that is in there already */

    /* Scroll state (double-precision main-axis offset for exact 1M-row positioning). */
    double scroll_pos_d;
    double over;                 /* rows are shown this far beyond scroll_pos_d, while a finger pulls them over the end */
    bool scroll_placed;             /* set by the app since the last layout: counts in the new one */
    bool anchor_stale;              /* scrolled by someone since the last layout: see lnv_wlv_capture_anchor_ */
    bool syncing_scroll_prop;
    uint32_t goal_index;            /* the row that the list was last asked to show */
    LnvListScrollAlign goal_align;
    uint32_t goal_tries;            /* > 0: look again after measuring whether it is where it should be */
    LnvRect last_content;
    float last_viewport_main;
    float last_viewport_cross;
    bool sb_visible;
    bool sb_overlay;
    /* Latch: did not fit without a classic scrollbar at this viewport/grid config (KI-379). */
    bool sb_latched;
    bool sb_latch_horiz;
    float sb_latch_main;
    float sb_latch_cross;
    double sb_latch_ins_main;
    uint32_t sb_latch_count;
    LnvUiListGeo_ sb_latch_geo;

    /* Scroll anchor for preserving viewport across INSERT/REMOVE/MOVE/RESET. */
    bool has_anchor;
    uint32_t anchor_index;
    uint64_t anchor_key;
    double anchor_offset; /* from the start of its row to the scroll position */
    double anchor_pos;    /* the scroll position when the anchor was chosen */

    /* Range-compressed selection + cached keys for RESET remapping. */
    LnvVec sel_ranges;     /* LnvUiListRange_ */
    LnvVec sel_ranges_tmp; /* LnvUiListRange_ (reused scratch for MOVE) */
    LnvVec sel_keys;       /* uint64_t (cached when selected_count <= LNV_WLV_KEY_CACHE_CAP) */
    LnvVec sel_keys_tmp;   /* uint64_t (reused scratch for reading them again) */
    bool sel_keys_complete; /* those of all selected rows are there; there may be some of rows that have gone, too */
    uint32_t sel_gen;      /* counts what changes the selected rows or their numbers (lnv_wlv_sel_snapshot_keys_) */
    uint32_t late_keys;    /* LNV_WLV_KEY_*: those to be read when the list is as far as the model (lnv_wlv_read_late_keys_) */
    uint32_t primary_index;
    uint64_t primary_key;
    uint32_t focused_index;
    uint64_t focused_key;
    bool single_on_release; /* the focused row was pressed, one of several selected ones: they may be dragged now */

    /* Row motion tracking (RFC-0047; no-op when ui->motion == NULL). */
    double mot_last_scroll;
    bool mot_batch_open;

    /* Sticky group header (RFC-0050 §3). */
    uint32_t sticky_index;
    LnvNode sticky_node;
    LnvRect sticky_rect;
    bool sticky_active;
    bool sticky_bad_logged;
} LnvUiListViewState_;

/* ==== Property Queries ======================================================================= */

static bool lnv_wlv_is_horizontal_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_ORIENTATION);
    LnvValue v;
    if (p == NULL) return false;
    (void)lnv_uiprop_eval_(ui, n, p, &v);
    return (v.type == LNV_VALUE_ENUM && v.u.bits == 0u);
}

/* A length that is 0 unless it makes sense. */
static double lnv_wlv_length_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, prop);
    LnvValue v;
    if (p != NULL) {
        (void)lnv_uiprop_eval_(ui, n, p, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f) && v.u.f > 0.0f) return (double)v.u.f;
    }
    return 0.0;
}

static double lnv_wlv_est_extent_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_ESTIMATED_ITEM_EXTENT);
    LnvValue v;
    if (p != NULL) {
        (void)lnv_uiprop_eval_(ui, n, p, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f) && v.u.f >= 1.0f) return (double)v.u.f;
    }
    return 32.0;
}

/* The layout in a list that has `cross` DIP across for its items. */
static LnvUiListGeo_ lnv_wlv_geo_for_(const LnvUi *ui, const LnvUiNode_ *n, double cross)
{
    double min_tile = lnv_wlv_length_(ui, n, LNV_PROP_MIN_TILE_EXTENT);
    LnvUiListGeo_ g;
    memset(&g, 0, sizeof(g));
    g.cols = 1u;
    g.fixed = lnv_wlv_length_(ui, n, LNV_PROP_ITEM_EXTENT);
    g.est = lnv_wlv_est_extent_(ui, n);
    g.gap = lnv_wlv_length_(ui, n, LNV_PROP_GAP);
    g.tile = cross;
    if (min_tile > 0.0) {
        double fit;
        g.grid = true;
        g.cross_gap = lnv_wlv_length_(ui, n, LNV_PROP_CROSS_GAP);
        /* A width that is meant to fit exactly may be rounded down a little. */
        fit = floor((cross + g.cross_gap) / (min_tile + g.cross_gap) + 1e-5);
        if (fit >= 2.0) {
            g.cols = fit < (double)LNV_WLV_MAX_COLS ? (uint32_t)fit : LNV_WLV_MAX_COLS;
            g.tile = fmax(1.0, (cross - (double)(g.cols - 1u) * g.cross_gap) / (double)g.cols);
        }
        g.fixed += g.tile * lnv_wlv_length_(ui, n, LNV_PROP_TILE_ASPECT);
        if (g.fixed > 0.0) g.fixed = fmin(fmax(g.fixed, 1.0), 1e7);
    }
    return g;
}

static double lnv_wlv_overscan_(const LnvUi *ui, const LnvUiNode_ *n, double vp_main)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_OVERSCAN);
    LnvValue v;
    if (p != NULL) {
        (void)lnv_uiprop_eval_(ui, n, p, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f) && v.u.f > 0.0f) return (double)v.u.f;
    }
    return vp_main > 0.0 ? vp_main : 256.0;
}

static uint32_t lnv_wlv_sel_mode_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_SELECTION_MODE);
    LnvValue v;
    if (p != NULL) {
        (void)lnv_uiprop_eval_(ui, n, p, &v);
        if (v.type == LNV_VALUE_ENUM && v.u.bits <= 2u) return v.u.bits;
    }
    return 1u; /* single */
}

static uint32_t lnv_wlv_model_count_(const LnvUiListViewState_ *st)
{
    uint32_t c;
    if (st->model == NULL || st->model->vtbl == NULL || st->model->vtbl->count == NULL) return 0u;
    c = st->model->vtbl->count(st->model);
    return c > LNV_LIST_MAX_ITEMS ? LNV_LIST_MAX_ITEMS : c;
}

static uint64_t lnv_wlv_model_key_(const LnvUiListViewState_ *st, uint32_t index)
{
    if (st->model == NULL || st->model->vtbl == NULL) return 0u;
    if (st->model->vtbl->item_key != NULL) return st->model->vtbl->item_key(st->model, index);
    return (uint64_t)index + 1u;
}

static uint32_t lnv_wlv_model_view_type_(const LnvUiListViewState_ *st, uint32_t index)
{
    if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->item_view_type != NULL) {
        return st->model->vtbl->item_view_type(st->model, index);
    }
    return 0u;
}

/* ==== Variable-Extent Fenwick Tree =========================================================== */

static void lnv_wlv_fenwick_free_(LnvUi *ui, LnvUiListViewState_ *st)
{
    if (st->fenwick_delta != NULL) {
        lnv_free(ui->alloc, st->fenwick_delta, (size_t)st->fenwick_cap * sizeof(float), LNV_ALIGNOF(float));
        st->fenwick_delta = NULL;
    }
    if (st->fenwick_bit != NULL) {
        lnv_free(ui->alloc, st->fenwick_bit, ((size_t)st->fenwick_cap + 1u) * sizeof(float), LNV_ALIGNOF(float));
        st->fenwick_bit = NULL;
    }
    st->fenwick_len = 0u;
    st->fenwick_cap = 0u;
    st->avg_measured = 0.0;
}

static void lnv_wlv_fenwick_rebuild_(LnvUiListViewState_ *st)
{
    uint32_t i, n = st->fenwick_len;
    if (st->fenwick_bit == NULL || st->fenwick_delta == NULL) return;
    st->fenwick_bit[0] = 0.0f;
    for (i = 1u; i <= n; ++i) st->fenwick_bit[i] = st->fenwick_delta[i - 1u];
    for (i = 1u; i <= n; ++i) {
        uint32_t parent = i + (i & (0u - i));
        if (parent <= n) st->fenwick_bit[parent] += st->fenwick_bit[i];
    }
}

static LnvResult lnv_wlv_fenwick_ensure_(LnvUi *ui, LnvUiListViewState_ *st, uint32_t count)
{
    if (count == 0u) {
        st->fenwick_len = 0u;
        return LNV_OK;
    }
    if (count > st->fenwick_cap) {
        uint32_t new_cap = (st->fenwick_cap == 0u) ? count : (st->fenwick_cap > LNV_LIST_MAX_ITEMS / 2u ? LNV_LIST_MAX_ITEMS : st->fenwick_cap * 2u);
        size_t d_bytes = 0u, b_bytes = 0u;
        float *nd, *nb;
        if (new_cap < count) new_cap = count;
        if (lnv_mul_overflow_size((size_t)new_cap, sizeof(float), &d_bytes) ||
            lnv_mul_overflow_size((size_t)new_cap + 1u, sizeof(float), &b_bytes)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        nd = (float *)lnv_alloc(ui->alloc, d_bytes, LNV_ALIGNOF(float));
        if (nd == NULL) return LNV_ERR_OUT_OF_MEMORY;
        nb = (float *)lnv_alloc(ui->alloc, b_bytes, LNV_ALIGNOF(float));
        if (nb == NULL) {
            lnv_free(ui->alloc, nd, d_bytes, LNV_ALIGNOF(float));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memset(nd, 0, d_bytes);
        if (st->fenwick_delta != NULL && st->fenwick_len > 0u) {
            uint32_t copy = st->fenwick_len < count ? st->fenwick_len : count;
            memcpy(nd, st->fenwick_delta, (size_t)copy * sizeof(float));
        }
        lnv_wlv_fenwick_free_(ui, st);
        st->fenwick_delta = nd;
        st->fenwick_bit = nb;
        st->fenwick_cap = new_cap;
        st->fenwick_len = count;
        lnv_wlv_fenwick_rebuild_(st);
    } else if (count > st->fenwick_len) {
        memset(st->fenwick_delta + st->fenwick_len, 0, (size_t)(count - st->fenwick_len) * sizeof(float));
        st->fenwick_len = count;
        lnv_wlv_fenwick_rebuild_(st);
    } else if (count < st->fenwick_len) {
        st->fenwick_len = count;
        lnv_wlv_fenwick_rebuild_(st);
    }
    return LNV_OK;
}

static void lnv_wlv_fenwick_set_delta_(LnvUi *ui, LnvUiListViewState_ *st, uint32_t idx, float new_delta,
                                       uint32_t total_count)
{
    float diff;
    uint32_t i;
    if (idx >= total_count) return;
    if (st->fenwick_delta == NULL) {
        if (fabsf(new_delta) < 0.01f) return;
        if (lnv_wlv_fenwick_ensure_(ui, st, total_count) != LNV_OK) return;
    } else if (idx >= st->fenwick_len) {
        if (lnv_wlv_fenwick_ensure_(ui, st, total_count) != LNV_OK) return;
    }
    diff = new_delta - st->fenwick_delta[idx];
    if (fabsf(diff) < 0.01f) return;
    st->fenwick_delta[idx] = new_delta;
    for (i = idx + 1u; i <= st->fenwick_len; i += (i & (0u - i))) {
        st->fenwick_bit[i] += diff;
    }
}

static double lnv_wlv_bit_prefix_(const LnvUiListViewState_ *st, uint32_t count)
{
    double sum = 0.0;
    uint32_t i = count;
    if (st->fenwick_bit == NULL || st->fenwick_len == 0u || count == 0u) return 0.0;
    if (i > st->fenwick_len) i = st->fenwick_len;
    while (i > 0u) {
        sum += (double)st->fenwick_bit[i];
        i -= (i & (0u - i));
    }
    return sum;
}

/* ==== Geometry Math (O(1) Fixed / O(log N) Variable) ========================================= */

static uint32_t lnv_wlv_rows_(const LnvUiListGeo_ *g, uint32_t count)
{
    return count / g->cols + (count % g->cols != 0u ? 1u : 0u);
}

static bool lnv_wlv_knows_rows_(const LnvUiListViewState_ *st, const LnvUiListGeo_ *g)
{
    return st->fenwick_delta != NULL && st->fenwick_cols == g->cols;
}

static double lnv_wlv_row_extent_(const LnvUiListViewState_ *st, const LnvUiListGeo_ *g, uint32_t row)
{
    if (g->fixed > 0.0) return g->fixed;
    if (lnv_wlv_knows_rows_(st, g) && row < st->fenwick_len) {
        double v = g->est + (double)st->fenwick_delta[row];
        return v >= 1.0 ? v : 1.0;
    }
    return g->est;
}

static double lnv_wlv_offset_of_(const LnvUiListViewState_ *st, const LnvUiListGeo_ *g, uint32_t row)
{
    if (row == 0u) return 0.0;
    if (g->fixed > 0.0) return (double)row * (g->fixed + g->gap);
    return (double)row * (g->est + g->gap) + (lnv_wlv_knows_rows_(st, g) ? lnv_wlv_bit_prefix_(st, row) : 0.0);
}

/* Of `count` items. */
static double lnv_wlv_total_extent_(const LnvUiListViewState_ *st, const LnvUiListGeo_ *g, uint32_t count)
{
    uint32_t rows = lnv_wlv_rows_(g, count);
    return rows == 0u ? 0.0 : lnv_wlv_offset_of_(st, g, rows) - g->gap;
}

static uint32_t lnv_wlv_row_at_(const LnvUiListViewState_ *st, const LnvUiListGeo_ *g, uint32_t count, double off)
{
    uint32_t rows = lnv_wlv_rows_(g, count), lo, hi;
    if (rows == 0u || !(off > 0.0)) return 0u;
    if (g->fixed > 0.0 || !lnv_wlv_knows_rows_(st, g)) {
        double row = off / ((g->fixed > 0.0 ? g->fixed : g->est) + g->gap);
        return row >= (double)rows ? rows - 1u : (uint32_t)row;
    }
    lo = 0u;
    hi = rows - 1u;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo + 1u) / 2u;
        if (lnv_wlv_offset_of_(st, g, mid) <= off) {
            lo = mid;
        } else {
            hi = mid - 1u;
        }
    }
    return lo;
}

/* ==== Selection (Range-Compressed Intervals + Cached Keys) =================================== */

static uint32_t lnv_wlv_sel_count_(const LnvUiListViewState_ *st)
{
    size_t i;
    uint64_t total = 0u;
    for (i = 0u; i < st->sel_ranges.count; ++i) {
        const LnvUiListRange_ *r = LNV_VEC_AT(&st->sel_ranges, LnvUiListRange_, i);
        total += (uint64_t)(r->end - r->start) + 1u;
    }
    return total > UINT32_MAX ? UINT32_MAX : (uint32_t)total;
}

static bool lnv_wlv_sel_contains_(const LnvUiListViewState_ *st, uint32_t idx)
{
    size_t lo = 0u, hi = st->sel_ranges.count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        const LnvUiListRange_ *r = LNV_VEC_AT(&st->sel_ranges, LnvUiListRange_, mid);
        if (idx < r->start) {
            hi = mid;
        } else if (idx > r->end) {
            lo = mid + 1u;
        } else {
            return true;
        }
    }
    return false;
}

/* Whose keys may have to be read once more. */
#define LNV_WLV_KEY_SELECTION 1u
#define LNV_WLV_KEY_PRIMARY   2u
#define LNV_WLV_KEY_FOCUS     4u
#define LNV_WLV_KEY_ANCHOR    8u

/* The model has said that it has changed, and the list has not taken that in yet: a row has not the same number in both. */
static bool lnv_wlv_model_is_ahead_(const LnvUiListViewState_ *st)
{
    return st->pending_reset || st->pending_count > 0u;
}

/* Asks for the key of the row `*index`. The model can change the rows or the selection meanwhile. If the list takes that in at once,
 * the model is asked for the row that is that one now. If it waits for the next update, nobody knows whose key this is: it is 0, and
 * read again later. When the model is ahead before that, someone in one of its functions means the row that has this number there:
 * the key is good for a RESET, and is read again later as well. */
static void lnv_wlv_ask_key_(LnvUiListViewState_ *st, const uint32_t *index, uint64_t *out_key, uint32_t whose)
{
    const bool ahead = lnv_wlv_model_is_ahead_(st);
    uint32_t tries;
    *out_key = 0u; /* that of another row, which a RESET must not find now */
    st->late_keys |= whose;
    for (tries = 0u; tries < 4u; ++tries) {
        const uint32_t gen = st->sel_gen, at = *index;
        const uint64_t key = at != LNV_LIST_NO_INDEX ? lnv_wlv_model_key_(st, at) : 0u;
        if (st->sel_gen != gen || *index != at) continue;
        if (ahead || !lnv_wlv_model_is_ahead_(st)) *out_key = key;
        if (!lnv_wlv_model_is_ahead_(st)) st->late_keys &= ~whose;
        return;
    }
}

static void lnv_wlv_ask_primary_key_(LnvUiListViewState_ *st)
{
    lnv_wlv_ask_key_(st, &st->primary_index, &st->primary_key, LNV_WLV_KEY_PRIMARY);
}

static LnvUiNode_ *lnv_wlv_catch_up_node_(LnvUi *ui, LnvNode list_view);

/* The keyboard goes to a row. Returns where that is after the model was asked for its key: elsewhere if rows have come or gone, and
 * LNV_LIST_NO_INDEX if this one has. If item_key queued further model changes (e.g. a nested RESET), catch them up before acting on
 * focused_index so stale pre-RESET indices are never selected (KI-2095). */
static uint32_t lnv_wlv_focus_row_(LnvUi *ui, LnvUiNode_ **io_node, uint32_t row)
{
    LnvNode h = (*io_node)->self_handle;
    LnvUiListViewState_ *st = (LnvUiListViewState_ *)(*io_node)->widget_state;
    st->focused_index = row;
    st->focus_gone = false;
    lnv_wlv_ask_key_(st, &st->focused_index, &st->focused_key, LNV_WLV_KEY_FOCUS);
    *io_node = lnv_ui_get_node_(ui, h);
    if (*io_node == NULL) return LNV_LIST_NO_INDEX;
    st = (LnvUiListViewState_ *)(*io_node)->widget_state;
    if (lnv_wlv_model_is_ahead_(st) && !st->in_sync_or_flush) {
        *io_node = lnv_wlv_catch_up_node_(ui, h);
        if (*io_node == NULL) return LNV_LIST_NO_INDEX;
        st = (LnvUiListViewState_ *)(*io_node)->widget_state;
    }
    if (st->focus_gone || lnv_wlv_model_is_ahead_(st) || (st->late_keys & LNV_WLV_KEY_FOCUS) != 0u) {
        return LNV_LIST_NO_INDEX;
    }
    return st->focused_index;
}

/* The row of the keyboard becomes the primary one. */
static void lnv_wlv_make_primary_(LnvUiListViewState_ *st)
{
    st->primary_index = st->focused_index;
    st->primary_key = st->focused_key;
    st->late_keys &= ~LNV_WLV_KEY_PRIMARY;
    if ((st->late_keys & LNV_WLV_KEY_FOCUS) != 0u) st->late_keys |= LNV_WLV_KEY_PRIMARY;
}

/* Nothing is selected. */
static void lnv_wlv_sel_drop_(LnvUiListViewState_ *st)
{
    st->sel_gen++;
    st->sel_ranges.count = 0u;
    st->sel_keys.count = 0u;
    st->sel_keys_complete = true;
    st->primary_index = LNV_LIST_NO_INDEX;
    st->primary_key = 0u;
    st->late_keys &= ~(LNV_WLV_KEY_SELECTION | LNV_WLV_KEY_PRIMARY);
}

/* Reads the keys of the selected rows into `out`. Returns false if the application has done something meanwhile: then `out` has
 * those that were read before that. */
static bool lnv_wlv_sel_read_keys_(LnvUiListViewState_ *st, LnvVec *out)
{
    const uint32_t gen = st->sel_gen;
    const bool ahead = lnv_wlv_model_is_ahead_(st);
    size_t i;
    uint32_t k;
    for (i = 0u; i < st->sel_ranges.count; ++i) {
        const LnvUiListRange_ r = *LNV_VEC_AT(&st->sel_ranges, LnvUiListRange_, i);
        for (k = r.start; k <= r.end; ++k) {
            const uint64_t key = lnv_wlv_model_key_(st, k);
            if (st->sel_gen != gen) return false; /* it has selected other rows, or the rows have other numbers */
            if (lnv_wlv_model_is_ahead_(st) != ahead) {
                st->late_keys |= LNV_WLV_KEY_SELECTION;
                return false;
            }
            (void)lnv_vec_push(out, &key);
            if (k == r.end) break;
        }
    }
    return true;
}

/* The rows that are selected are other ones now, and nothing is known of them. What the application does while their keys are read
 * either reads them itself or makes them late. */
static void lnv_wlv_sel_snapshot_keys_(LnvUiListViewState_ *st)
{
    const uint32_t total = lnv_wlv_sel_count_(st);
    st->sel_gen++;
    st->sel_keys.count = 0u;
    st->sel_keys_complete = total == 0u;
    st->late_keys &= ~LNV_WLV_KEY_SELECTION;
    if (total == 0u || st->model == NULL || total > LNV_WLV_KEY_CACHE_CAP) return;
    if (lnv_vec_reserve(&st->sel_keys, total) != LNV_OK) return;
    if (!lnv_wlv_sel_read_keys_(st, &st->sel_keys)) return;
    st->sel_keys_complete = true;
    if (lnv_wlv_model_is_ahead_(st)) st->late_keys |= LNV_WLV_KEY_SELECTION;
}

/* Fewer rows are selected, or they have other numbers. Until all their keys are read, those that were there stay: a RESET can come
 * at any time, and finds the rows with them. */
static void lnv_wlv_sel_read_again_(LnvUiListViewState_ *st)
{
    const uint32_t total = lnv_wlv_sel_count_(st);
    st->late_keys &= ~LNV_WLV_KEY_SELECTION;
    if (total == 0u || st->model == NULL || total > LNV_WLV_KEY_CACHE_CAP) {
        st->sel_keys.count = 0u;
        st->sel_keys_complete = total == 0u;
        return;
    }
    st->sel_keys_tmp.count = 0u;
    if (lnv_vec_reserve(&st->sel_keys_tmp, total) != LNV_OK) return;
    if (lnv_wlv_sel_read_keys_(st, &st->sel_keys_tmp)) {
        const LnvVec swap = st->sel_keys;
        st->sel_keys = st->sel_keys_tmp;
        st->sel_keys_tmp = swap;
        st->sel_keys_complete = true;
    }
}

/* The list is as far as the model now, so that the numbers of the rows are good for asking for their keys. If the model changes
 * once more meanwhile, the rest is late again. */
static void lnv_wlv_read_late_keys_(LnvUiListViewState_ *st)
{
    if (st->late_keys == 0u || lnv_wlv_model_is_ahead_(st)) return;
    if ((st->late_keys & LNV_WLV_KEY_SELECTION) != 0u) lnv_wlv_sel_read_again_(st);
    if ((st->late_keys & LNV_WLV_KEY_PRIMARY) != 0u && !lnv_wlv_model_is_ahead_(st)) lnv_wlv_ask_primary_key_(st);
    if ((st->late_keys & LNV_WLV_KEY_FOCUS) != 0u && !lnv_wlv_model_is_ahead_(st)) {
        lnv_wlv_ask_key_(st, &st->focused_index, &st->focused_key, LNV_WLV_KEY_FOCUS);
    }
    if ((st->late_keys & LNV_WLV_KEY_ANCHOR) != 0u && !lnv_wlv_model_is_ahead_(st)) {
        lnv_wlv_ask_key_(st, &st->anchor_index, &st->anchor_key, LNV_WLV_KEY_ANCHOR);
    }
}

static void lnv_wlv_sel_sync_realized_states_(LnvUi *ui, LnvUiListViewState_ *st)
{
    size_t i;
    for (i = 0u; i < st->active.count; ++i) {
        const LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
        const LnvUiNode_ *in = lnv_ui_get_node_(ui, a->node);
        bool want = lnv_wlv_sel_contains_(st, a->index);
        if (in != NULL && (((in->states & LNV_STATE_SELECTED) != 0u) != want)) {
            (void)lnv_node_set_state(ui, a->node, LNV_STATE_SELECTED, want);
        }
    }
}

static void lnv_wlv_emit_selection_change_(LnvUi *ui, LnvUiListViewState_ *st)
{
    LnvListSelectionEventArgs args;
    args.primary_index = st->primary_index;
    args.selected_count = lnv_wlv_sel_count_(st);
    lnv_wlv_sel_sync_realized_states_(ui, st);
    (void)lnv_uiev_dispatch_ext_(ui, st->self_node, LNV_UI_EVENT_SELECTION_CHANGE, LNV_ROUTING_BUBBLE, &args);
}

static LnvResult lnv_wlv_sel_insert_range_(LnvUiListViewState_ *st, uint32_t start, uint32_t end)
{
    size_t i = 0u;
    LnvUiListRange_ nr;
    if (start > end) {
        uint32_t t = start;
        start = end;
        end = t;
    }
    nr.start = start;
    nr.end = end;
    while (i < st->sel_ranges.count) {
        LnvUiListRange_ *r = LNV_VEC_AT(&st->sel_ranges, LnvUiListRange_, i);
        if (r->end + 1u < nr.start && r->end != UINT32_MAX) {
            i++;
            continue;
        }
        if (nr.end + 1u < r->start && nr.end != UINT32_MAX) break;
        if (r->start < nr.start) nr.start = r->start;
        if (r->end > nr.end) nr.end = r->end;
        /* Remove merged entry r */
        if (i + 1u < st->sel_ranges.count) {
            memmove(LNV_VEC_AT(&st->sel_ranges, LnvUiListRange_, i),
                    LNV_VEC_AT(&st->sel_ranges, LnvUiListRange_, i + 1u),
                    (st->sel_ranges.count - i - 1u) * sizeof(LnvUiListRange_));
        }
        st->sel_ranges.count--;
    }
    if (lnv_vec_reserve(&st->sel_ranges, st->sel_ranges.count + 1u) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
    st->sel_ranges.count++;
    if (i + 1u < st->sel_ranges.count) {
        LnvUiListRange_ *arr = (LnvUiListRange_ *)st->sel_ranges.data;
        memmove(&arr[i + 1u], &arr[i], (st->sel_ranges.count - i - 1u) * sizeof(LnvUiListRange_));
    }
    ((LnvUiListRange_ *)st->sel_ranges.data)[i] = nr;
    return LNV_OK;
}

static void lnv_wlv_select_focused_(LnvUi *ui, LnvUiListViewState_ *st)
{
    st->sel_ranges.count = 0u;
    (void)lnv_wlv_sel_insert_range_(st, st->focused_index, st->focused_index);
    lnv_wlv_make_primary_(st);
    lnv_wlv_sel_snapshot_keys_(st);
    lnv_wlv_emit_selection_change_(ui, st);
}

static void lnv_wlv_sel_remove_index_(LnvUiListViewState_ *st, uint32_t idx)
{
    size_t i;
    for (i = 0u; i < st->sel_ranges.count; ++i) {
        LnvUiListRange_ *r = LNV_VEC_AT(&st->sel_ranges, LnvUiListRange_, i);
        if (idx < r->start) return;
        if (idx > r->end) continue;
        if (r->start == r->end) {
            if (i + 1u < st->sel_ranges.count) {
                memmove(LNV_VEC_AT(&st->sel_ranges, LnvUiListRange_, i),
                        LNV_VEC_AT(&st->sel_ranges, LnvUiListRange_, i + 1u),
                        (st->sel_ranges.count - i - 1u) * sizeof(LnvUiListRange_));
            }
            st->sel_ranges.count--;
        } else if (idx == r->start) {
            r->start++;
        } else if (idx == r->end) {
            r->end--;
        } else {
            LnvUiListRange_ right;
            right.start = idx + 1u;
            right.end = r->end;
            r->end = idx - 1u;
            if (lnv_vec_reserve(&st->sel_ranges, st->sel_ranges.count + 1u) == LNV_OK) {
                LnvUiListRange_ *arr = (LnvUiListRange_ *)st->sel_ranges.data;
                st->sel_ranges.count++;
                if (i + 2u < st->sel_ranges.count) {
                    memmove(&arr[i + 2u], &arr[i + 1u], (st->sel_ranges.count - i - 2u) * sizeof(LnvUiListRange_));
                }
                arr[i + 1u] = right;
            }
        }
        return;
    }
}

static int lnv_wlv_u32_cmp_(const void *a, const void *b)
{
    uint32_t ua = *(const uint32_t *)a;
    uint32_t ub = *(const uint32_t *)b;
    if (ua < ub) return -1;
    if (ua > ub) return 1;
    return 0;
}

/* ==== Recycle Pool Management ================================================================ */

static LnvUiListPoolBucket_ *lnv_wlv_find_pool_(LnvUiListViewState_ *st, uint32_t view_type, bool create)
{
    size_t i;
    for (i = 0u; i < st->pools.count; ++i) {
        LnvUiListPoolBucket_ *b = LNV_VEC_AT(&st->pools, LnvUiListPoolBucket_, i);
        if (b->view_type == view_type) return b;
    }
    if (!create) return NULL;
    {
        LnvUiListPoolBucket_ nb;
        nb.view_type = view_type;
        lnv_vec_init(&nb.nodes, st->ui->alloc, sizeof(LnvNode), LNV_ALIGNOF(LnvNode));
        if (lnv_vec_push(&st->pools, &nb) != LNV_OK) return NULL;
        return LNV_VEC_AT(&st->pools, LnvUiListPoolBucket_, st->pools.count - 1u);
    }
}

/* A node that is not in the tree, for a row of this type: a recycled one, or a new one. */
static LnvResult lnv_wlv_take_node_(LnvUi *ui, LnvUiListViewState_ *st, uint32_t view_type, LnvNode *out)
{
    LnvUiListPoolBucket_ *b = lnv_wlv_find_pool_(st, view_type, false);
    uint32_t saved_lay = ui->in_layout_depth;
    LnvResult r;
    out->id = 0u;
    if (b != NULL && b->nodes.count > 0u) {
        (void)lnv_vec_pop(&b->nodes, out);
        return LNV_OK;
    }
    ui->in_layout_depth = 0u;
    ui->callback_depth++;
    st->delegate_depth++;
    r = st->delegate.create_item(ui, view_type, st->delegate.user, out);
    st->delegate_depth--;
    ui->callback_depth--;
    ui->in_layout_depth = saved_lay;
    return r;
}

static void lnv_wlv_bind_node_(LnvUi *ui, LnvUiListViewState_ *st, LnvNode node, uint32_t idx)
{
    uint32_t saved_lay = ui->in_layout_depth;
    ui->in_layout_depth = 0u;
    ui->callback_depth++;
    st->delegate_depth++;
    st->delegate.bind_item(ui, node, st->model, idx, st->delegate.user);
    st->delegate_depth--;
    ui->callback_depth--;
    ui->in_layout_depth = saved_lay;
}

static void lnv_wlv_sticky_clear_node_(LnvUi *ui, LnvNode node)
{
    LnvUiNode_ *in = lnv_ui_get_node_(ui, node);
    if (in != NULL) in->layout_cache.sticky &= (uint8_t)(0xFFu ^ LNV_UI_STICKY_STUCK_);
}

static LNV_UI_NOINLINE_ uint32_t lnv_wlv_header_of_(const LnvUi *ui, LnvUiListViewState_ *st, uint32_t idx)
{
    uint32_t h;
    if (!st->has_delegate || st->delegate.header_of == NULL || st->model == NULL || idx >= st->cached_count) {
        return LNV_LIST_NO_INDEX;
    }
    ui->self_mut->callback_depth++;
    st->delegate_depth++;
    h = st->delegate.header_of(st->model, idx, st->delegate.user);
    st->delegate_depth--;
    ui->self_mut->callback_depth--;
    if (h == LNV_LIST_NO_INDEX) return LNV_LIST_NO_INDEX;
    if (h > idx || h >= st->cached_count) {
        if (!st->sticky_bad_logged) {
            st->sticky_bad_logged = true;
            LNV_LOG_WARNF(ui->ctx, "ui", "ListView: header_of(%u) returned %u (> index or >= count %u); ignoring",
                          (unsigned)idx, (unsigned)h, (unsigned)st->cached_count);
        }
        return LNV_LIST_NO_INDEX;
    }
    return h;
}

static bool lnv_wlv_recycle_one_(LnvUi *ui, LnvUiListViewState_ *st, uint32_t view_type, LnvNode node,
                                 uint32_t max_pool, bool allow_exit, uint64_t key, bool from_reset)
{
    LnvNode list_h = st->self_node;
    LnvUiListPoolBucket_ *b;
    uint32_t saved_lay = ui->in_layout_depth;
    /* Keep delegate_depth > 0 across unbind_item, row_exit, and pool-full lnv_node_destroy so
     * FOCUS_LOST / teardown listeners cannot replace the delegate or model mid-iteration. */
    st->delegate_depth++;
    lnv_wlv_sticky_clear_node_(ui, node);
    if (st->has_delegate && st->delegate.unbind_item != NULL) {
        ui->in_layout_depth = 0u;
        ui->callback_depth++;
        st->delegate.unbind_item(ui, node, st->delegate.user);
        ui->callback_depth--;
        ui->in_layout_depth = saved_lay;
    }
    if (lnv_ui_get_node_(ui, list_h) == NULL) return false;
    if (allow_exit) {
        if (ui->motion != NULL && st->mot_batch_open &&
            ui->motion->hooks->row_exit(ui, list_h, node, key, from_reset ? LNV_MOT_EXIT_RESET : 0u)) {
            if (lnv_ui_get_node_(ui, list_h) == NULL) return false;
            st->delegate_depth--;
            return true;
        }
        if (lnv_ui_get_node_(ui, list_h) == NULL) return false;
        if (lnv_ui_get_node_(ui, node) == NULL) {
            st->delegate_depth--;
            return true;
        }
    }
    lnv_uitree_detach_internal_(ui, node);
    b = lnv_wlv_find_pool_(st, view_type, true);
    if (b != NULL && b->nodes.count < (size_t)max_pool && lnv_vec_push(&b->nodes, &node) == LNV_OK) {
        st->delegate_depth--;
        return true;
    }
    ui->in_layout_depth = 0u;
    lnv_node_destroy(ui, node);
    ui->in_layout_depth = saved_lay;
    if (lnv_ui_get_node_(ui, list_h) == NULL) return false;
    st->delegate_depth--;
    return true;
}

static bool lnv_wlv_recycle_node_(LnvUi *ui, LnvUiListViewState_ *st, uint32_t view_type, LnvNode node, uint32_t max_pool)
{
    return lnv_wlv_recycle_one_(ui, st, view_type, node, max_pool, false, 0u, false);
}

static LNV_UI_NOINLINE_ void lnv_wlv_mot_push_(LnvUi *ui, LnvUiListViewState_ *st, bool after)
{
    size_t i;
    for (i = 0u; i < st->active.count; ++i) {
        LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
        uint32_t fl = after ? LNV_MOT_ROW_AFTER : 0u;
        if (!after && a->pending_recycle) continue;
        if (st->sticky_active && a->index == st->sticky_index) {
            if (after) {
                a->mot_kept = a->mot_moved = a->mot_from_reset = false;
                ui->motion->hooks->forget(ui, a->node);
            }
            continue;
        }
        if (after) {
            if (a->mot_kept) fl |= LNV_MOT_ROW_KEPT;
            if (a->mot_moved) fl |= LNV_MOT_ROW_MOVED;
            a->mot_kept = a->mot_moved = a->mot_from_reset = false;
        }
        ui->motion->hooks->row_put(ui, st->self_node, a->node, a->key, a->index, fl);
    }
}

static LNV_UI_NOINLINE_ void lnv_wlv_mot_begin_(LnvUi *ui, const LnvUiNode_ *n, LnvUiListViewState_ *st,
                                                const LnvListChange *c)
{
    uint32_t fl;
    if (ui->motion == NULL || n == NULL || !n->layout.has_arranged) return;
    fl = (lnv_wlv_is_horizontal_(ui, n) ? LNV_MOT_OPEN_HORIZ : 0u) |
         (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->item_key != NULL ? LNV_MOT_OPEN_KEYS : 0u) |
         (c == NULL || c->kind == LNV_LIST_CHANGE_RESET ? LNV_MOT_OPEN_RESET : 0u);
    if (ui->motion->hooks->rows_open(ui, st->self_node, st->last_content, fl)) {
        st->mot_batch_open = true;
        lnv_wlv_mot_push_(ui, st, false);
    }
    ui->motion->hooks->rows_mark(ui, st->self_node, 0u, c, c != NULL ? 1u : 0u, NULL, 0u);
}

static LNV_UI_NOINLINE_ void lnv_wlv_mot_commit_(LnvUi *ui, LnvUiListViewState_ *st, bool horiz, uint32_t cols)
{
    double cur_s = st->scroll_pos_d + st->over;
    double ds = st->mot_last_scroll - cur_s;
    st->mot_last_scroll = cur_s;
    if (ui->motion == NULL) { st->mot_batch_open = false; return; }
    if (st->mot_batch_open) {
        lnv_wlv_mot_push_(ui, st, true);
        st->mot_batch_open = false;
    }
    ui->motion->hooks->rows_end(ui, st->self_node, st->last_content, cols,
                                horiz && fabs(ds) > 1e-4 ? (float)ds : 0.0f,
                                !horiz && fabs(ds) > 1e-4 ? (float)ds : 0.0f);
}

static LNV_UI_NOINLINE_ void lnv_wlv_mot_clear_(LnvUi *ui, LnvUiListViewState_ *st)
{
    st->mot_batch_open = false;
    if (ui->motion != NULL) ui->motion->hooks->rows_end(ui, st->self_node, st->last_content, 0u, 0.0f, 0.0f);
}

static bool lnv_wlv_recycle_all_active_(LnvUi *ui, LnvUiListViewState_ *st, bool destroy_nodes)
{
    LnvNode list_h = st->self_node;
    size_t i;
    st->in_sync_or_flush = true; /* what the model says in here is for later: it would put the rows into another order */
    st->delegate_depth++; /* for the handlers that hear of a row that loses the focus */
    for (i = 0u; i < st->active.count; ++i) {
        LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
        if (destroy_nodes) {
            if (st->has_delegate && st->delegate.unbind_item != NULL) {
                ui->callback_depth++;
                st->delegate_depth++;
                st->delegate.unbind_item(ui, a->node, st->delegate.user);
                if (lnv_ui_get_node_(ui, list_h) == NULL) {
                    ui->callback_depth--;
                    return false;
                }
                st->delegate_depth--;
                ui->callback_depth--;
            }
            lnv_uitree_detach_internal_(ui, a->node);
            lnv_node_destroy(ui, a->node);
            if (lnv_ui_get_node_(ui, list_h) == NULL) return false;
        } else {
            if (!lnv_wlv_recycle_node_(ui, st, a->view_type, a->node, 256u)) return false;
        }
    }
    st->active.count = 0u;
    st->delegate_depth--;
    st->in_sync_or_flush = false; /* nobody comes here from where it is set */
    return true;
}

static void lnv_wlv_destroy_all_pools_(LnvUi *ui, LnvUiListViewState_ *st)
{
    size_t i, j;
    for (i = 0u; i < st->pools.count; ++i) {
        LnvUiListPoolBucket_ *b = LNV_VEC_AT(&st->pools, LnvUiListPoolBucket_, i);
        for (j = 0u; j < b->nodes.count; ++j) {
            LnvNode h = *LNV_VEC_AT(&b->nodes, LnvNode, j);
            lnv_node_destroy(ui, h);
        }
        lnv_vec_destroy(&b->nodes);
    }
    st->pools.count = 0u;
}

/* ==== Scroll Sync & Anchoring ================================================================ */

/* contentInsets along the list, and how much of the view they leave. */
typedef struct LnvUiListRoom_ {
    double lead, trail, avail;
} LnvUiListRoom_;

static LnvUiListRoom_ lnv_wlv_room_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiListViewState_ *st)
{
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    bool horiz = lnv_wlv_is_horizontal_(ui, n);
    LnvUiListRoom_ out;
    out.lead = (double)(horiz ? ins.left : ins.top);
    out.trail = (double)(horiz ? ins.right : ins.bottom);
    out.avail = fmax(0.0, (double)st->last_viewport_main - out.lead - out.trail);
    return out;
}

/* What is left across the list for its items. */
static double lnv_wlv_cross_(const LnvUi *ui, const LnvUiNode_ *n, float cross, bool with_bar)
{
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    float room = fmaxf(0.0f, cross - (lnv_wlv_is_horizontal_(ui, n) ? ins.top + ins.bottom : ins.left + ins.right));
    float items = room - (with_bar ? LNV_W_SCROLLBAR_THICKNESS : 0.0f);
    return (double)(items >= 1.0f ? items : (room > 0.0f ? room : 1.0f));
}

/* The layout that the scroll position counts in. After a change of the tiles that is the old one until the list is laid
 * out again, and finds its place in the new one. */
static LnvUiListGeo_ lnv_wlv_geo_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiListViewState_ *st)
{
    LnvUiListGeo_ g;
    if (st->laid.grid) return st->laid;
    g = lnv_wlv_geo_for_(ui, n, lnv_wlv_cross_(ui, n, st->last_viewport_cross, st->sb_visible && !st->sb_overlay));
    return g.grid && st->laid.cols != 0u ? st->laid : g;
}

static double lnv_wlv_max_scroll_in_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiListViewState_ *st,
                                     const LnvUiListGeo_ *g)
{
    LnvUiListRoom_ room = lnv_wlv_room_(ui, n, st);
    return lnv_uiscroll_max_(lnv_wlv_total_extent_(st, g, st->cached_count), room.lead + room.trail,
                             (double)st->last_viewport_main);
}

static double lnv_wlv_max_scroll_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiListViewState_ *st)
{
    LnvUiListGeo_ g = lnv_wlv_geo_(ui, n, st);
    return lnv_wlv_max_scroll_in_(ui, n, st, &g);
}

static void lnv_wlv_set_scroll_d_(LnvUi *ui, LnvUiNode_ *n, LnvUiListViewState_ *st, double pos, bool emit_event)
{
    bool horiz = lnv_wlv_is_horizontal_(ui, n);
    double max_s = lnv_wlv_max_scroll_(ui, n, st);
    const double prev = st->scroll_pos_d, seen = prev > max_s ? fmin(prev, fmax(st->mot_last_scroll, max_s)) : prev;
    LnvVec2 offset;

    if (emit_event) {
        lnv_uiscroll_moved_(ui, st->self_node);
        st->goal_tries = 0u;
        st->anchor_stale = true;
    }
    if (!isfinite(pos) || pos < 0.0) pos = 0.0;
    if (pos > max_s) pos = max_s;
    st->scroll_pos_d = pos;
    if (!emit_event) st->mot_last_scroll += (pos - seen);   /* nobody has seen it beyond the end, where the application may have put it */

    /* Update LNV_PROP_SCROLL_OFFSET without re-triggering property_changed loop (0 allocs when slot exists). */
    offset = horiz ? lnv_vec2((float)pos, 0.0f) : lnv_vec2(0.0f, (float)pos);
    {
        const LnvNode lv_h = st->self_node;
        const LnvUiNode_ *n2;
        st->syncing_scroll_prop = true;
        (void)lnv_uiscroll_write_(ui, lv_h, offset); /* the position in double precision is what counts */
        n2 = lnv_ui_get_node_(ui, lv_h);
        if (n2 == NULL || n2->widget_state == NULL) return;
        st = (LnvUiListViewState_ *)n2->widget_state;
        st->syncing_scroll_prop = false;
    }

    if (fabs(pos - prev) > 1e-4) {
        LnvNode lv_h = st->self_node;
        lnv_ui_mark_node_dirty_handle_(ui, lv_h, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
        if (emit_event) {
            LnvScrollEventArgs sa;
            sa.offset = offset;
            sa.delta = horiz ? lnv_vec2((float)(pos - prev), 0.0f) : lnv_vec2(0.0f, (float)(pos - prev));
            (void)lnv_uiev_dispatch_ext_(ui, lv_h, LNV_UI_EVENT_SCROLL, LNV_ROUTING_BUBBLE, &sa);
        }
    }
}

/* Where the list has to be for item `idx` to be shown at `align`. */
static double lnv_wlv_pos_for_item_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiListViewState_ *st, uint32_t idx,
                                    LnvListScrollAlign align)
{
    LnvUiListGeo_ g = lnv_wlv_geo_(ui, n, st);
    double row_top = lnv_wlv_offset_of_(st, &g, idx / g.cols);
    double row_ext = lnv_wlv_row_extent_(st, &g, idx / g.cols);
    double avail = lnv_wlv_room_(ui, n, st).avail;
    double pad_top = 0.0;
    double target;

    if (!lnv_wlv_is_horizontal_(ui, n) && !g.grid && st->has_delegate && st->delegate.header_of != NULL &&
        (align == LNV_LIST_SCROLL_START || align == LNV_LIST_SCROLL_NEAREST)) {
        uint32_t hdr = lnv_wlv_header_of_(ui, st, idx);
        if (hdr != LNV_LIST_NO_INDEX && hdr != idx) {
            double hdr_h = lnv_wlv_row_extent_(st, &g, hdr);
            if (hdr_h > 0.0 && hdr_h < avail) pad_top = hdr_h;
        }
    }

    if (align == LNV_LIST_SCROLL_START) {
        target = row_top - pad_top;
    } else if (align == LNV_LIST_SCROLL_CENTER) {
        target = row_top - 0.5 * (avail - row_ext);
    } else if (align == LNV_LIST_SCROLL_END) {
        target = row_top + row_ext - avail;
    } else {
        target = lnv_uiscroll_nearest_(st->scroll_pos_d, row_top - pad_top, row_top + row_ext - pad_top, avail - pad_top);
    }
    return fmin(fmax(0.0, target), lnv_wlv_max_scroll_(ui, n, st));
}

static void lnv_wlv_scroll_range_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollRange_ *io_range)
{
    LnvUiListViewState_ *st = (LnvUiListViewState_ *)n->widget_state;
    int axis = lnv_wlv_is_horizontal_(ui, n) ? 0 : 1;
    double max_s = lnv_wlv_max_scroll_(ui, n, st);
    double pos = fmin(st->scroll_pos_d, max_s);
    io_range->back[axis] = pos;
    io_range->forward[axis] = max_s - pos;
    if (io_range->wants_goal && st->goal_index < st->cached_count) {
        /* The rows on the way there are measured only now, so the row is not where it was thought to be. */
        io_range->has_goal = true;
        io_range->goal[axis] = lnv_wlv_pos_for_item_(ui, n, st, st->goal_index, st->goal_align) - pos;
    }
}

static void lnv_wlv_scroll_by_(LnvUi *ui, LnvNode list_view, const double *delta)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, list_view);
    LnvUiListViewState_ *st = n != NULL ? (LnvUiListViewState_ *)n->widget_state : NULL;
    if (st == NULL) return;
    lnv_wlv_set_scroll_d_(ui, n, st, fmin(st->scroll_pos_d, lnv_wlv_max_scroll_(ui, n, st)) +
                          delta[lnv_wlv_is_horizontal_(ui, n) ? 0 : 1], true);
}

/* The anchor is another row now, whose key nobody knows yet. */
static void lnv_wlv_anchor_key_later_(LnvUiListViewState_ *st)
{
    st->anchor_key = 0u;
    st->late_keys |= LNV_WLV_KEY_ANCHOR;
}

static void lnv_wlv_capture_anchor_(LnvUiListViewState_ *st, const LnvUiListGeo_ *g)
{
    uint32_t row;
    if (st->cached_count == 0u || st->model == NULL) {
        st->has_anchor = false;
        return;
    }
    /* A position at the start of a row may come out a little before it: rows are multiplied and divided, and scrollOffset
       is a float. What is left of the row before cannot be seen, and going by it would lose a row with each resize. */
    row = lnv_wlv_row_at_(st, g, st->cached_count, st->scroll_pos_d + 0.01 + st->scroll_pos_d * 1e-7);
    /* Unless someone has scrolled, another item of this row that is the anchor stays that, or each change of the number
       of columns would go back to the start of a row, and resizing a window back and forth would scroll up. */
    if (st->anchor_stale || !st->has_anchor || st->anchor_index >= st->cached_count || st->anchor_index / g->cols != row) {
        st->anchor_index = row * g->cols;
    }
    st->anchor_stale = false;
    st->has_anchor = true;
    if (lnv_wlv_model_is_ahead_(st)) lnv_wlv_anchor_key_later_(st);
    else lnv_wlv_ask_key_(st, &st->anchor_index, &st->anchor_key, LNV_WLV_KEY_ANCHOR);
    st->anchor_offset = st->scroll_pos_d - lnv_wlv_offset_of_(st, g, row);
    st->anchor_pos = st->scroll_pos_d;
}

/* Whether the item at the start of the view has to be found again, as the layout `g` puts it somewhere else.
 * *out_share: how much of its row was out of view. */
static bool lnv_wlv_loses_place_(LnvUiListViewState_ *st, const LnvUiListGeo_ *g, double *out_share)
{
    LnvUiListGeo_ was = st->laid;
    if (st->scroll_placed || !st->has_anchor || was.cols == 0u || (!was.grid && !g->grid) ||
        (was.cols == g->cols && was.fixed == g->fixed && was.est == g->est && was.gap == g->gap)) {
        return false;
    }
    if (st->scroll_pos_d != st->anchor_pos || st->anchor_index >= st->cached_count) lnv_wlv_capture_anchor_(st, &was);
    if (!st->has_anchor) return false;
    *out_share = fmax(0.0, st->anchor_offset) / (lnv_wlv_row_extent_(st, &was, st->anchor_index / was.cols) + was.gap);
    return true;
}

static double lnv_wlv_anchor_pos_(const LnvUiListViewState_ *st, const LnvUiListGeo_ *g, double share)
{
    uint32_t row = st->anchor_index / g->cols;
    return lnv_wlv_offset_of_(st, g, row) + share * (lnv_wlv_row_extent_(st, g, row) + g->gap);
}

/* ==== Model Change Notification & Batch Flush (RFC-0014 §2) ================================== */

static void lnv_wlv_reverse_floats_(float *arr, uint32_t lo, uint32_t hi_excl)
{
    while (lo + 1u < hi_excl) {
        float tmp = arr[lo];
        arr[lo] = arr[hi_excl - 1u];
        arr[hi_excl - 1u] = tmp;
        lo++;
        hi_excl--;
    }
}

uint32_t lnv_wlv_map_move_index_(uint32_t idx, uint32_t from, uint32_t cnt, uint32_t to)
{
    if (idx == LNV_LIST_NO_INDEX) return LNV_LIST_NO_INDEX;
    if (idx >= from && idx < from + cnt) return to + (idx - from);
    if (to > from) {
        if (idx >= from + cnt && idx < to + cnt) return idx - cnt;
    } else if (to < from) {
        if (idx >= to && idx < from) return idx + cnt;
    }
    return idx;
}

static int lnv_wlv_range_cmp_(const void *a, const void *b)
{
    const LnvUiListRange_ *ra = (const LnvUiListRange_ *)a;
    const LnvUiListRange_ *rb = (const LnvUiListRange_ *)b;
    if (ra->start < rb->start) return -1;
    if (ra->start > rb->start) return 1;
    if (ra->end < rb->end) return -1;
    if (ra->end > rb->end) return 1;
    return 0;
}

/* Ascending ranges that touch or overlap become one. */
static void lnv_wlv_ranges_merge_(LnvVec *ranges)
{
    size_t i, cw = 0u;
    for (i = 1u; i < ranges->count; ++i) {
        LnvUiListRange_ *prev = LNV_VEC_AT(ranges, LnvUiListRange_, cw);
        LnvUiListRange_ *cur = LNV_VEC_AT(ranges, LnvUiListRange_, i);
        if (prev->end + 1u >= cur->start) {
            if (cur->end > prev->end) prev->end = cur->end;
        } else {
            *LNV_VEC_AT(ranges, LnvUiListRange_, ++cw) = *cur;
        }
    }
    if (ranges->count > 1u) ranges->count = cw + 1u;
}

void lnv_w_list_ranges_sort_(LnvVec *ranges)
{
    if (ranges->count > 1u) qsort(ranges->data, ranges->count, sizeof(LnvUiListRange_), lnv_wlv_range_cmp_);
    lnv_wlv_ranges_merge_(ranges);
}

bool lnv_w_list_ranges_change_(LnvVec *ranges, LnvVec *tmp, const LnvListChange *c)
{
    uint32_t cnt = c->count;
    bool gone = false;
    size_t i;
    if (c->kind == LNV_LIST_CHANGE_INSERT) {
        uint32_t idx = c->index;
        for (i = 0u; i < ranges->count; ++i) {
            LnvUiListRange_ *r = LNV_VEC_AT(ranges, LnvUiListRange_, i);
            if (r->start >= idx) {
                r->start += cnt;
                r->end += cnt;
            } else if (r->end >= idx) {
                LnvUiListRange_ right;
                right.start = idx + cnt;
                right.end = r->end + cnt;
                r->end = idx - 1u;
                if (lnv_vec_reserve(ranges, ranges->count + 1u) == LNV_OK) {
                    LnvUiListRange_ *arr = (LnvUiListRange_ *)ranges->data;
                    ranges->count++;
                    if (i + 2u < ranges->count) {
                        memmove(&arr[i + 2u], &arr[i + 1u], (ranges->count - i - 2u) * sizeof(LnvUiListRange_));
                    }
                    arr[i + 1u] = right;
                    i++;
                }
            }
        }
    } else if (c->kind == LNV_LIST_CHANGE_REMOVE) {
        uint32_t idx = c->index, end_excl = c->index + cnt;
        {
            size_t w = 0u;
            for (i = 0u; i < ranges->count; ++i) {
                LnvUiListRange_ r = *LNV_VEC_AT(ranges, LnvUiListRange_, i);
                if (r.end < idx) {
                    *LNV_VEC_AT(ranges, LnvUiListRange_, w++) = r;
                } else if (r.start >= end_excl) {
                    r.start -= cnt;
                    r.end -= cnt;
                    *LNV_VEC_AT(ranges, LnvUiListRange_, w++) = r;
                } else {
                    uint32_t keep_left = (r.start < idx) ? (idx - r.start) : 0u;
                    uint32_t keep_right = (r.end >= end_excl) ? (r.end - end_excl + 1u) : 0u;
                    gone = true;
                    if (keep_left + keep_right > 0u) {
                        LnvUiListRange_ nr;
                        nr.start = (keep_left > 0u) ? r.start : idx;
                        nr.end = nr.start + keep_left + keep_right - 1u;
                        *LNV_VEC_AT(ranges, LnvUiListRange_, w++) = nr;
                    }
                }
            }
            ranges->count = w;
            lnv_wlv_ranges_merge_(ranges);
        }
    } else if (c->kind == LNV_LIST_CHANGE_MOVE) {
        uint32_t from = c->index, to = c->to_index;
        /* Remap range-compressed selection in O(R log R) without expanding ranges. */
        if (ranges->count > 0u) {
            uint32_t span_lo = (to < from) ? to : from;
            uint32_t span_hi = (to > from) ? (to + cnt - 1u) : (from + cnt - 1u);
            uint32_t moved_lo = from;
            uint32_t moved_hi = from + cnt - 1u;
            tmp->count = 0u;
            for (i = 0u; i < ranges->count; ++i) {
                LnvUiListRange_ r = *LNV_VEC_AT(ranges, LnvUiListRange_, i);
                /* Cut points dividing [r.start, r.end] into uniformly-shifted sub-intervals, in order; some may be equal. */
                uint32_t cuts[4];
                uint32_t nc = 0u, ci;
                uint32_t cur_s = r.start;
                if (span_lo > r.start && span_lo <= r.end) cuts[nc++] = span_lo;
                if (moved_lo > r.start && moved_lo <= r.end) cuts[nc++] = moved_lo;
                if (moved_hi + 1u > r.start && moved_hi + 1u <= r.end) cuts[nc++] = moved_hi + 1u;
                if (span_hi + 1u > r.start && span_hi + 1u <= r.end) cuts[nc++] = span_hi + 1u;
                for (ci = 0u; ci <= nc; ++ci) {
                    uint32_t seg_end = (ci < nc) ? (cuts[ci] - 1u) : r.end;
                    if (ci < nc && cuts[ci] <= cur_s) continue;
                    if (cur_s <= seg_end) {
                        LnvUiListRange_ mr;
                        mr.start = lnv_wlv_map_move_index_(cur_s, from, cnt, to);
                        mr.end = lnv_wlv_map_move_index_(seg_end, from, cnt, to);
                        (void)lnv_vec_push(tmp, &mr);
                        cur_s = seg_end + 1u;
                    }
                }
            }
            lnv_w_list_ranges_sort_(tmp);
            {
                LnvVec sw = *ranges;
                *ranges = *tmp;
                *tmp = sw;
            }
        }
    }
    return gone;
}

static void lnv_wlv_sort_active_by_index_(LnvUiListViewState_ *st)
{
    size_t i, j;
    for (i = 1u; i < st->active.count; ++i) {
        LnvUiListActive_ key = *LNV_VEC_AT(&st->active, LnvUiListActive_, i);
        j = i;
        while (j > 0u) {
            LnvUiListActive_ *prev = LNV_VEC_AT(&st->active, LnvUiListActive_, j - 1u);
            if (prev->index <= key.index) break;
            *LNV_VEC_AT(&st->active, LnvUiListActive_, j) = *prev;
            j--;
        }
        *LNV_VEC_AT(&st->active, LnvUiListActive_, j) = key;
    }
}

static void lnv_wlv_tell_drag_(LnvUiListViewState_ *st, const LnvListChange *change)
{
    if (st->ui->drag != NULL) st->ui->drag->hooks->rows_changed(st->ui, st->self_node, change);
}

/* Where the row with this key is, LNV_LIST_NO_INDEX if nowhere or if the key is 0. */
static uint32_t lnv_wlv_index_of_key_(const LnvUiListViewState_ *st, uint64_t key, uint32_t count)
{
    const uint32_t index = key != 0u ? st->model->vtbl->index_of_key(st->model, key) : LNV_LIST_NO_INDEX;
    return index < count ? index : LNV_LIST_NO_INDEX;
}

static void lnv_wlv_apply_reset_state_(LnvUi *ui, LnvUiNode_ *n, LnvUiListViewState_ *st)
{
    uint32_t new_count = lnv_wlv_model_count_(st);
    uint32_t old_sel_count = lnv_wlv_sel_count_(st);
    bool has_lookup = (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->index_of_key != NULL);
    bool primary_selected = st->primary_index != LNV_LIST_NO_INDEX && lnv_wlv_sel_contains_(st, st->primary_index);
    LnvUiListGeo_ g = lnv_wlv_geo_(ui, n, st);
    size_t i;
    lnv_wlv_mot_begin_(ui, n, st, NULL);
    st->sticky_index = LNV_LIST_NO_INDEX;
    st->sticky_node.id = 0u;
    st->sticky_active = false;
    st->goal_index = LNV_LIST_NO_INDEX;
    st->read_anew = true;

    /* Reset Fenwick deltas (rows have changed identity/order). */
    if (st->fenwick_delta != NULL) {
        lnv_wlv_fenwick_free_(ui, st);
    }
    st->sb_latched = false;
    st->cached_count = new_count;
    for (i = 0u; i < st->active.count; ++i) {
        LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
        a->pending_recycle = true;
        a->pending_rebind = false;
        a->mot_from_reset = true;
        a->index = LNV_LIST_NO_INDEX;
    }
    st->needs_rebind_all = true;
    st->pending_work = true;

    if (has_lookup && new_count > 0u) {
        /* 1. Remap scroll anchor by anchor_key. */
        if (st->has_anchor && st->anchor_key != 0u) {
            uint32_t ni = st->model->vtbl->index_of_key(st->model, st->anchor_key);
            if (ni < new_count) {
                double new_pos = lnv_wlv_offset_of_(st, &g, ni / g.cols) + st->anchor_offset;
                st->anchor_index = ni;
                lnv_wlv_set_scroll_d_(ui, n, st, new_pos, false);
            } else {
                lnv_wlv_set_scroll_d_(ui, n, st, 0.0, false);
                st->has_anchor = false;
            }
        } else {
            st->has_anchor = false;
            lnv_wlv_set_scroll_d_(ui, n, st, st->scroll_pos_d, false);
        }

        /* 2. Remap focused row by focused_key. */
        st->focused_index = lnv_wlv_index_of_key_(st, st->focused_key, new_count);

        /* 3. Remap selection by cached keys (and by primary_key if they are not all there). Those of rows that are not found
         * stay until the keys are read again: if the model changes meanwhile, the next RESET may find them. */
        st->sel_gen++;
        st->sel_ranges.count = 0u;
        st->primary_index = lnv_wlv_index_of_key_(st, st->primary_key, new_count);
        for (i = 0u; i < st->sel_keys.count; ++i) {
            const uint32_t ni = st->model->vtbl->index_of_key(st->model, *LNV_VEC_AT(&st->sel_keys, uint64_t, i));
            if (ni < new_count) (void)lnv_wlv_sel_insert_range_(st, ni, ni); /* here a key may be 0 */
        }
        if (!st->sel_keys_complete && primary_selected && st->primary_index != LNV_LIST_NO_INDEX) {
            (void)lnv_wlv_sel_insert_range_(st, st->primary_index, st->primary_index);
        }
        st->late_keys = LNV_WLV_KEY_SELECTION;
        if (old_sel_count > 0u || lnv_wlv_sel_count_(st) > 0u) {
            st->pending_sel_event = true;
        }
    } else {
        /* No index_of_key (or empty model): clear selection, reset focus, scroll back to top (RFC-0014 §2). */
        lnv_wlv_sel_drop_(st);
        st->focused_index = LNV_LIST_NO_INDEX;
        st->focused_key = 0u;
        st->has_anchor = false;
        st->late_keys = 0u;
        lnv_uiscroll_stop_(ui, st->self_node);
        lnv_wlv_set_scroll_d_(ui, n, st, 0.0, false);
        if (old_sel_count > 0u) {
            st->pending_sel_event = true;
        }
    }
    {
        LnvListChange reset;
        memset(&reset, 0, sizeof(reset));
        reset.kind = LNV_LIST_CHANGE_RESET;
        lnv_wlv_tell_drag_(st, &reset);
    }
    if (st->pending_count > 0u) { /* the model has changed while it was asked: some of its answers have that in them already */
        st->pending_count = 0u;
        st->pending_reset = true;
    }
    if (!st->pending_reset) { /* otherwise the next one looks for these once more */
        if (st->focused_index == LNV_LIST_NO_INDEX) st->focused_key = 0u;
        if (st->primary_index == LNV_LIST_NO_INDEX) st->primary_key = 0u;
    }
}

static void lnv_wlv_apply_change_state_(LnvUi *ui, LnvUiNode_ *n, LnvUiListViewState_ *st, const LnvListChange *c)
{
    LnvUiListGeo_ g = lnv_wlv_geo_(ui, n, st);
    uint32_t old_count = st->cached_count;
    size_t i;

    if (c->kind == LNV_LIST_CHANGE_UPDATE) {
        if (c->count == 0u) return;
        lnv_wlv_tell_drag_(st, c);
        for (i = 0u; i < st->active.count; ++i) {
            LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
            if (!a->pending_recycle && a->index >= c->index && a->index < c->index + c->count) {
                a->pending_rebind = true;
                st->pending_work = true;
            }
        }
        return;
    }
    st->goal_index = LNV_LIST_NO_INDEX; /* rows have other numbers now; what is left of the way stays right */
    st->sel_gen++;
    if (!st->sel_keys_complete) st->late_keys |= LNV_WLV_KEY_SELECTION;

    if (c->kind == LNV_LIST_CHANGE_INSERT) {
        uint32_t idx = c->index;
        uint32_t cnt = c->count;
        uint32_t new_count;
        double anchor_was;
        /* A change that does not fit the rows we know, or that would pass LNV_LIST_MAX_ITEMS, is resynchronised
           from model->count() like a RESET: clamping it would break new_count == old_count + cnt, which the
           row shifts below rely on. old_count <= LNV_LIST_MAX_ITEMS, so the subtraction cannot wrap. */
        if (cnt == 0u || idx > old_count || cnt > LNV_LIST_MAX_ITEMS - old_count) {
            lnv_wlv_apply_reset_state_(ui, n, st);
            return;
        }
        lnv_wlv_mot_begin_(ui, n, st, c);
        lnv_wlv_tell_drag_(st, c);
        new_count = old_count + cnt;
        anchor_was = st->has_anchor ? lnv_wlv_offset_of_(st, &g, st->anchor_index / g.cols) : 0.0;
        if (g.cols > 1u) {
            /* The rows consist of other items now. Those in view are measured again, and for the others the heights that
               were there are a better guess than none: with that the thumb would jump each time an item is added. */
            if (st->fenwick_delta != NULL) (void)lnv_wlv_fenwick_ensure_(ui, st, lnv_wlv_rows_(&g, new_count));
        } else if (st->fenwick_delta != NULL) {
            if (lnv_wlv_fenwick_ensure_(ui, st, new_count) == LNV_OK && idx < old_count) {
                uint32_t move_n = old_count - idx;
                if (move_n > 0u) {
                    memmove(st->fenwick_delta + idx + cnt, st->fenwick_delta + idx, (size_t)move_n * sizeof(float));
                }
                memset(st->fenwick_delta + idx, 0, (size_t)cnt * sizeof(float));
                lnv_wlv_fenwick_rebuild_(st);
            }
        }
        st->cached_count = new_count;
        st->pending_work = true;
        for (i = 0u; i < st->active.count; ++i) {
            LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
            if (!a->pending_recycle && a->index >= idx) a->index += cnt;
        }
        (void)lnv_w_list_ranges_change_(&st->sel_ranges, &st->sel_ranges_tmp, c);
        if (st->primary_index != LNV_LIST_NO_INDEX && st->primary_index >= idx) st->primary_index += cnt;
        if (st->focused_index != LNV_LIST_NO_INDEX && st->focused_index >= idx) st->focused_index += cnt;
        if (st->sticky_index != LNV_LIST_NO_INDEX && st->sticky_index >= idx) st->sticky_index += cnt;
        if (st->has_anchor && idx <= st->anchor_index) {
            st->anchor_index += cnt;
            lnv_wlv_set_scroll_d_(ui, n, st, st->scroll_pos_d - anchor_was +
                                  lnv_wlv_offset_of_(st, &g, st->anchor_index / g.cols), false);
        }
        return;
    }

    if (c->kind == LNV_LIST_CHANGE_REMOVE) {
        uint32_t idx = c->index;
        uint32_t cnt = c->count;
        uint32_t end_excl;
        double anchor_was;
        bool sel_changed;
        if (cnt == 0u || idx >= old_count || cnt > old_count - idx) {
            lnv_wlv_apply_reset_state_(ui, n, st);
            return;
        }
        lnv_wlv_mot_begin_(ui, n, st, c);
        lnv_wlv_tell_drag_(st, c);
        end_excl = idx + cnt;
        anchor_was = st->has_anchor ? lnv_wlv_offset_of_(st, &g, st->anchor_index / g.cols) : 0.0;
        if (g.cols > 1u) {
            if (st->fenwick_delta != NULL) (void)lnv_wlv_fenwick_ensure_(ui, st, lnv_wlv_rows_(&g, old_count - cnt));
        } else if (st->fenwick_delta != NULL && old_count > 0u) {
            if (end_excl < st->fenwick_len) {
                memmove(st->fenwick_delta + idx, st->fenwick_delta + end_excl,
                        (size_t)(st->fenwick_len - end_excl) * sizeof(float));
            }
            st->fenwick_len = (old_count - cnt) < st->fenwick_len ? (old_count - cnt) : st->fenwick_len;
            lnv_wlv_fenwick_rebuild_(st);
        }
        st->cached_count = old_count - cnt;
        st->pending_work = true;
        for (i = 0u; i < st->active.count; ++i) {
            LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
            if (a->pending_recycle) continue;
            if (a->index >= idx && a->index < end_excl) {
                a->pending_recycle = true;
                a->pending_rebind = false;
                a->mot_from_reset = false;
                a->index = LNV_LIST_NO_INDEX;
            } else if (a->index >= end_excl) {
                a->index -= cnt;
            }
        }
        lnv_wlv_sort_active_by_index_(st); /* the layout may be next, and looks for the rows that are left */
        sel_changed = lnv_w_list_ranges_change_(&st->sel_ranges, &st->sel_ranges_tmp, c);
        if (st->primary_index != LNV_LIST_NO_INDEX) {
            if (st->primary_index >= idx && st->primary_index < end_excl) {
                st->primary_index = LNV_LIST_NO_INDEX;
                st->primary_key = 0u;
            } else if (st->primary_index >= end_excl) {
                st->primary_index -= cnt;
            }
        }
        if (st->focused_index != LNV_LIST_NO_INDEX) {
            if (st->focused_index >= idx && st->focused_index < end_excl) {
                st->focused_index = (st->cached_count > 0u) ? (idx < st->cached_count ? idx : st->cached_count - 1u)
                                                            : LNV_LIST_NO_INDEX;
                st->focused_key = 0u;
                st->focus_gone = true;
                st->single_on_release = false; /* the row that was pressed */
                st->late_keys |= LNV_WLV_KEY_FOCUS;
            } else if (st->focused_index >= end_excl) {
                st->focused_index -= cnt;
            }
        }
        if (st->sticky_index != LNV_LIST_NO_INDEX) {
            if (st->sticky_index >= idx && st->sticky_index < end_excl) {
                st->sticky_index = LNV_LIST_NO_INDEX;
                st->sticky_node.id = 0u;
                st->sticky_active = false;
            } else if (st->sticky_index >= end_excl) {
                st->sticky_index -= cnt;
            }
        }
        if (st->has_anchor) {
            if (idx < st->anchor_index) {
                const bool stays = end_excl <= st->anchor_index;
                double anchor_is;
                st->anchor_index = stays ? (st->anchor_index - cnt) : idx;
                anchor_is = lnv_wlv_offset_of_(st, &g, st->anchor_index / g.cols);
                if (st->cached_count == 0u) {
                    st->has_anchor = false;
                } else if (!stays) {
                    if (st->anchor_index >= st->cached_count) st->anchor_index = st->cached_count - 1u;
                    lnv_wlv_anchor_key_later_(st);
                }
                lnv_wlv_set_scroll_d_(ui, n, st, st->scroll_pos_d - anchor_was + anchor_is, false);
            } else {
                if (st->anchor_index >= idx && st->anchor_index < end_excl) {
                    if (st->cached_count == 0u) {
                        st->has_anchor = false;
                    } else {
                        if (st->anchor_index >= st->cached_count) st->anchor_index = st->cached_count - 1u;
                        lnv_wlv_anchor_key_later_(st);
                    }
                }
                lnv_wlv_set_scroll_d_(ui, n, st, st->scroll_pos_d, false);
            }
        }
        if (sel_changed) {
            st->late_keys |= LNV_WLV_KEY_SELECTION; /* until then those of the rows that have gone are there as well */
            st->pending_sel_event = true;
        }
        return;
    }

    if (c->kind == LNV_LIST_CHANGE_MOVE) {
        uint32_t from = c->index;
        uint32_t cnt = c->count;
        uint32_t to = c->to_index;
        double anchor_off_before = 0.0;
        bool use_anchor_for_move = false;
        if (cnt == 0u || from >= old_count || cnt > old_count - from || to > old_count - cnt) {
            lnv_wlv_apply_reset_state_(ui, n, st);
            return;
        }
        if (to == from) return;
        lnv_wlv_mot_begin_(ui, n, st, c);
        lnv_wlv_tell_drag_(st, c);
        /* PR #107 follow-up 1: if the current scroll anchor falls inside the moved slice [from, from+cnt),
         * do NOT let the viewport chase the moved item; instead pick the first visible non-moved row as anchor. */
        if (st->has_anchor && st->anchor_index < old_count) {
            if (st->anchor_index >= from && st->anchor_index < from + cnt) {
                uint32_t alt = LNV_LIST_NO_INDEX;
                uint32_t vis_start = st->anchor_index;
                uint32_t vis_end = old_count;
                uint32_t k;
                if (st->last_viewport_main > 0.0f) {
                    vis_start = g.cols * lnv_wlv_row_at_(st, &g, old_count, st->scroll_pos_d);
                    vis_end = g.cols * (lnv_wlv_row_at_(st, &g, old_count,
                                                        st->scroll_pos_d + lnv_wlv_room_(ui, n, st).avail) + 1u);
                    if (vis_end > old_count) vis_end = old_count;
                }
                for (k = vis_start; k < vis_end; ++k) {
                    if (k < from || k >= from + cnt) {
                        alt = k;
                        break;
                    }
                }
                if (alt != LNV_LIST_NO_INDEX) {
                    st->anchor_index = alt;
                    lnv_wlv_anchor_key_later_(st);
                    anchor_off_before = lnv_wlv_offset_of_(st, &g, alt / g.cols);
                    use_anchor_for_move = true;
                }
            } else {
                anchor_off_before = lnv_wlv_offset_of_(st, &g, st->anchor_index / g.cols);
                use_anchor_for_move = true;
            }
        }
        /* Rotate Fenwick deltas in-place via 3-reversal block rotate (zero heap allocs). */
        if (g.cols == 1u && st->fenwick_delta != NULL && st->fenwick_len > 0u) {
            uint32_t flen = st->fenwick_len;
            if (to > from && to + cnt <= flen) {
                lnv_wlv_reverse_floats_(st->fenwick_delta, from, from + cnt);
                lnv_wlv_reverse_floats_(st->fenwick_delta, from + cnt, to + cnt);
                lnv_wlv_reverse_floats_(st->fenwick_delta, from, to + cnt);
                lnv_wlv_fenwick_rebuild_(st);
            } else if (to < from && from + cnt <= flen) {
                lnv_wlv_reverse_floats_(st->fenwick_delta, to, from);
                lnv_wlv_reverse_floats_(st->fenwick_delta, from, from + cnt);
                lnv_wlv_reverse_floats_(st->fenwick_delta, to, from + cnt);
                lnv_wlv_fenwick_rebuild_(st);
            }
        }
        /* Remap realized active row indices & keep sorted ascending (pending_recycle rows sit at LNV_LIST_NO_INDEX). */
        for (i = 0u; i < st->active.count; ++i) {
            LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
            if (!a->pending_recycle) {
                if (a->index >= from && a->index < from + cnt) a->mot_moved = true;
                a->index = lnv_wlv_map_move_index_(a->index, from, cnt, to);
            }
        }
        lnv_wlv_sort_active_by_index_(st);

        (void)lnv_w_list_ranges_change_(&st->sel_ranges, &st->sel_ranges_tmp, c);

        if (st->primary_index != LNV_LIST_NO_INDEX) {
            st->primary_index = lnv_wlv_map_move_index_(st->primary_index, from, cnt, to);
        }
        if (st->focused_index != LNV_LIST_NO_INDEX) {
            st->focused_index = lnv_wlv_map_move_index_(st->focused_index, from, cnt, to);
        }
        if (st->sticky_index != LNV_LIST_NO_INDEX) {
            st->sticky_index = lnv_wlv_map_move_index_(st->sticky_index, from, cnt, to);
        }
        if (use_anchor_for_move && st->has_anchor && st->anchor_index < old_count) {
            double anchor_off_after;
            st->anchor_index = lnv_wlv_map_move_index_(st->anchor_index, from, cnt, to);
            anchor_off_after = lnv_wlv_offset_of_(st, &g, st->anchor_index / g.cols);
            lnv_wlv_set_scroll_d_(ui, n, st, st->scroll_pos_d + (anchor_off_after - anchor_off_before), false);
        }
        st->pending_work = true;
        return;
    }

    lnv_wlv_apply_reset_state_(ui, n, st);
}

static void lnv_wlv_model_changed_(LnvUiListViewState_ *st, const LnvListChange *change)
{
    LnvUiNode_ *n = lnv_ui_get_node_(st->ui, st->self_node);
    if (n == NULL) return;

    /* Update index-based state immediately while model reflects this exact change (RFC-0014 §2);
     * defer node recycling, rebinding, layout, and onSelectionChange dispatch to lnv_ui_update step 1d.
     * Re-entrant notifications arriving during sync/flush queue into st->pending[]. */
    if (st->in_sync_or_flush || st->pending_reset || st->pending_count > 0u) {
        if (change->kind == LNV_LIST_CHANGE_RESET || st->pending_reset || st->pending_count >= LNV_WLV_PENDING_CAP) {
            st->pending_reset = true;
            st->pending_count = 0u;
        } else {
            st->pending[st->pending_count++] = *change;
        }
    } else {
        st->in_sync_or_flush = st->taking_in = true; /* what the model says while it is asked is for later */
        st->delegate_depth++;
        lnv_wlv_apply_change_state_(st->ui, n, st, change);
        lnv_wlv_read_late_keys_(st);
        st->delegate_depth--;
        st->in_sync_or_flush = st->taking_in = false;
    }

    lnv_ui_mark_node_dirty_(st->ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER |
                                           LNV_UI_DIRTY_SEMANTICS);
}

static void lnv_wlv_on_model_changed_(void *user, const LnvListChange *change)
{
    LnvUiListViewState_ *st = (LnvUiListViewState_ *)user;
    LnvUi *ui = st != NULL ? st->ui : NULL;
    if (ui == NULL || change == NULL || lnv_ui_begin_call_(ui) != LNV_OK) return;
    lnv_wlv_model_changed_(st, change);
    (void)lnv_ui_end_call_(ui, LNV_OK);
}

static void lnv_wlv_flush_one_(LnvUi *ui, LnvNode handle)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, handle);
    LnvUiListViewState_ *st;
    size_t i;
    if (n == NULL || n->widget_state == NULL) return;
    st = (LnvUiListViewState_ *)n->widget_state;
    if (st->in_sync_or_flush || (!st->pending_reset && st->pending_count == 0u && !st->pending_work && !st->pending_sel_event)) return;

    st->in_sync_or_flush = st->taking_in = true;
    st->delegate_depth++;

    /* 1. Drain any re-entrant queued model changes. */
    if (st->pending_reset) {
        st->pending_reset = false;
        st->pending_count = 0u;
        lnv_wlv_apply_reset_state_(ui, n, st);
    } else if (st->pending_count > 0u) {
        LnvListChange local[LNV_WLV_PENDING_CAP];
        uint32_t cnt = st->pending_count;
        uint32_t k;
        memcpy(local, st->pending, (size_t)cnt * sizeof(LnvListChange));
        st->pending_count = 0u;
        for (k = 0u; k < cnt; ++k) {
            /* The rows that were filled after the model had changed show what has other numbers here. */
            if (local[k].kind != LNV_LIST_CHANGE_UPDATE &&
                !(local[k].kind == LNV_LIST_CHANGE_INSERT && local[k].index >= st->cached_count)) {
                st->needs_rebind_all = true;
            }
            st->read_anew = false;
            lnv_wlv_apply_change_state_(ui, n, st, &local[k]);
            if (st->pending_reset) {
                st->pending_reset = false;
                st->pending_count = 0u;
                lnv_wlv_apply_reset_state_(ui, n, st);
            }
            if (st->read_anew) break;
        }
    }

    lnv_wlv_read_late_keys_(st);
    st->taking_in = false;

    /* 2. Recycle active rows marked removed/reset & rebind rows marked updated. */
    if (st->pending_work) {
        /* Compact in place (no allocation that could fail and drop a kept row). */
        size_t w = 0u;
        st->pending_work = false;
        for (i = 0u; i < st->active.count; ++i) {
            LnvUiListActive_ a = *LNV_VEC_AT(&st->active, LnvUiListActive_, i);
            if (a.pending_recycle) {
                if (!lnv_wlv_recycle_one_(ui, st, a.view_type, a.node, 256u, true, a.key, a.mot_from_reset)) {
                    return;
                }
            } else {
                if (a.pending_rebind && st->has_delegate && st->delegate.bind_item != NULL && st->model != NULL &&
                    a.index < st->cached_count) {
                    a.pending_rebind = false;
                    lnv_wlv_bind_node_(ui, st, a.node, a.index);
                }
                *LNV_VEC_AT(&st->active, LnvUiListActive_, w++) = a;
            }
        }
        st->active.count = w;
        lnv_wlv_sort_active_by_index_(st);
    }
    st->delegate_depth--;
    st->in_sync_or_flush = false; /* the rows are as the model has them, and what a handler does to them is taken in at once */

    /* 3. Emit deferred selection-change event safely on owner thread in update step 1d. */
    if (st->pending_sel_event) {
        st->pending_sel_event = false;
        lnv_wlv_emit_selection_change_(ui, st);
    }

    lnv_ui_mark_node_dirty_handle_(ui, handle,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER |
                                       LNV_UI_DIRTY_SEMANTICS);
}

static void lnv_wlv_flush_models_(LnvUi *ui)
{
    size_t i;
    for (i = 0u; i < ui->list_views.count; ++i) {
        LnvNode h = *LNV_VEC_AT(&ui->list_views, LnvNode, i);
        if (lnv_ui_begin_call_(ui) != LNV_OK) return;
        lnv_wlv_flush_one_(ui, h);
        (void)lnv_ui_end_call_(ui, LNV_OK);
    }
}

/* Apply queued model changes for this list up to 4 rounds so cascading mutations from callbacks
 * (such as unbind_item firing RESET) settle before acting on row indices (KI-2095). */
static LnvUiNode_ *lnv_wlv_catch_up_node_(LnvUi *ui, LnvNode list_view)
{
    uint32_t tries;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, list_view);
    for (tries = 0u; tries < 4u && n != NULL; ++tries) {
        const LnvUiListViewState_ *st =
            (const LnvUiListViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_LIST_VIEW);
        if (st == NULL || st->in_sync_or_flush || !lnv_wlv_model_is_ahead_(st)) break;
        lnv_wlv_flush_one_(ui, list_view);
        n = lnv_ui_get_node_(ui, list_view);
    }
    return n;
}

static void lnv_wlv_catch_up_(LnvUi *ui)
{
    bool behind = true;
    uint32_t tries;
    size_t i;
    for (tries = 0u; tries < 4u && behind; ++tries) {
        behind = false;
        for (i = 0u; i < ui->list_views.count; ++i) {
            LnvNode h = *LNV_VEC_AT(&ui->list_views, LnvNode, i);
            const LnvUiNode_ *n = lnv_ui_get_node_(ui, h);
            const LnvUiListViewState_ *st = n != NULL ? (const LnvUiListViewState_ *)n->widget_state : NULL;
            /* Not a list that runs the callback from which this is called. */
            if (st == NULL || st->in_sync_or_flush || !lnv_wlv_model_is_ahead_(st) || lnv_ui_begin_call_(ui) != LNV_OK) continue;
            behind = true;
            lnv_wlv_flush_one_(ui, h);
            (void)lnv_ui_end_call_(ui, LNV_OK);
        }
    }
}

static bool lnv_wlv_needs_frame_(const LnvUi *ui)
{
    size_t i;
    for (i = 0u; i < ui->list_views.count; ++i) {
        LnvNode h = *LNV_VEC_AT(&ui->list_views, LnvNode, i);
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, h);
        const LnvUiListViewState_ *st;
        if (n == NULL || n->widget_state == NULL) continue;
        st = (const LnvUiListViewState_ *)n->widget_state;
        if (st->pending_reset || st->pending_count > 0u || st->pending_work || st->pending_sel_event) return true;
    }
    return false;
}

/* ==== Virtualization Window Synchronization (Zero Steady-State Allocs) ======================= */

static LnvUiListActive_ *lnv_wlv_find_active_(LnvUiListViewState_ *st, uint32_t idx)
{
    size_t lo = 0u, hi = st->active.count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, mid);
        if (idx < a->index) {
            hi = mid;
        } else if (idx > a->index) {
            lo = mid + 1u;
        } else {
            return a;
        }
    }
    return NULL;
}

/* Where item `index` is, in the list; `extent`: of its row, `ins`: contentInsets. */
static LnvRect lnv_wlv_item_rect_(const LnvUiNode_ *n, const LnvUiListViewState_ *st, const LnvUiListGeo_ *g, bool horiz,
                                  LnvThickness ins, uint32_t index, float extent)
{
    bool rtl = !horiz && n->layout_cache.direction == 2u;
    double off = lnv_wlv_offset_of_(st, g, index / g->cols) - st->scroll_pos_d - st->over;
    uint32_t col = rtl ? g->cols - 1u - index % g->cols : index % g->cols;
    float cross_at = horiz ? st->last_content.y + ins.top : st->last_content.x + ins.left;
    double main_at = (double)(horiz ? st->last_content.x + ins.left : st->last_content.y + ins.top);
    float across_at = (float)((double)cross_at + (double)col * (g->tile + g->cross_gap));
    if (horiz) return lnv_rect((float)(main_at + off), across_at, extent, (float)g->tile);
    return lnv_rect(across_at, (float)(main_at + off), (float)g->tile, extent);
}

static bool lnv_wlv_sb_latch_matches_(const LnvUiListViewState_ *st, bool horiz, double vp_main, double vp_cross,
                                      double ins_main, uint32_t count, const LnvUiListGeo_ *g_nobar)
{
    return st->sb_latched && st->sb_latch_horiz == horiz && st->sb_latch_count == count &&
           fabs(vp_main - (double)st->sb_latch_main) <= 0.5 &&
           fabs(vp_cross - (double)st->sb_latch_cross) <= 0.5 &&
           fabs(ins_main - st->sb_latch_ins_main) <= 0.5 &&
           st->sb_latch_geo.grid == g_nobar->grid &&
           st->sb_latch_geo.cols == g_nobar->cols &&
           fabs(st->sb_latch_geo.tile - g_nobar->tile) <= 0.5 &&
           fabs(st->sb_latch_geo.gap - g_nobar->gap) <= 0.5 &&
           fabs(st->sb_latch_geo.cross_gap - g_nobar->cross_gap) <= 0.5 &&
           st->sb_latch_geo.fixed == g_nobar->fixed;
}

static void lnv_wlv_sync_window_(const LnvWidgetSelf *self, LnvUiNode_ *n, LnvUiListViewState_ *st, LnvRect content_rect)
{
    LnvUi *ui = self->ui;
    bool horiz = lnv_wlv_is_horizontal_(ui, n);
    LnvUiListGeo_ g, g_nobar;
    LnvUiListRoom_ room;
    double vp_main = (double)(horiz ? content_rect.w : content_rect.h);
    double vp_cross = (double)(horiz ? content_rect.h : content_rect.w);
    uint32_t count = st->cached_count;
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    double max_s, pos, share = 0.0, overscan, keep_lo, keep_hi, view_lo;
    uint32_t first_row, last_row, first_idx, last_idx, vis_est, pool_cap, idx;
    uint32_t top_vis = 0u, sticky_idx = LNV_LIST_NO_INDEX;
    bool cut = false, moved, use_sticky, extra_sticky;
    size_t i;

    st->last_content = content_rect;
    st->last_viewport_main = (float)vp_main;
    st->last_viewport_cross = (float)vp_cross;
    st->over = (double)(horiz ? lnv_uiscroll_over_(ui, n->self_handle).x : lnv_uiscroll_over_(ui, n->self_handle).y);
    st->sb_overlay = lnv_uisb_overlay_(ui, n, false);

    if (count == 0u || !st->has_delegate || st->delegate.create_item == NULL || st->model == NULL || vp_main <= 0.0 ||
        vp_cross <= 0.0) {
        st->sticky_index = LNV_LIST_NO_INDEX;
        st->sticky_node.id = 0u;
        st->sticky_active = false;
        st->sb_latched = false;
        if (!lnv_wlv_recycle_all_active_(ui, st, false)) return;
        st->sb_visible = lnv_uisb_wanted_(ui, n, false);
        lnv_wlv_mot_commit_(ui, st, horiz, 1u);
        return;
    }

    /* Whether a grid needs a scrollbar depends on how many columns there are, and that on the scrollbar. If the size of
       the rows is known, there is one if the items do not fit without it. If not, what was measured last decides. */
    room = lnv_wlv_room_(ui, n, st);
    g_nobar = lnv_wlv_geo_for_(ui, n, lnv_wlv_cross_(ui, n, (float)vp_cross, false));
    if (st->sb_latched && (st->sb_overlay || g_nobar.fixed > 0.0 ||
                           !lnv_wlv_sb_latch_matches_(st, horiz, vp_main, vp_cross, room.lead + room.trail, count, &g_nobar))) {
        st->sb_latched = false;
    }
    g = g_nobar;
    if (!(g.fixed > 0.0) && st->sb_visible && !st->sb_overlay) {
        g = lnv_wlv_geo_for_(ui, n, lnv_wlv_cross_(ui, n, (float)vp_cross, true));
    }
    if (st->sb_latched) {
        st->sb_visible = lnv_uisb_wanted_(ui, n, true);
    } else if (g.fixed > 0.0 || st->laid.cols == 0u || st->laid.cols == g.cols) {
        st->sb_visible = lnv_uisb_wanted_(ui, n, lnv_wlv_max_scroll_in_(ui, n, st, &g) > 0.5);
    } else {
        st->sb_visible = lnv_uisb_wanted_(ui, n, st->sb_visible);
    }
    g = lnv_wlv_geo_for_(ui, n, lnv_wlv_cross_(ui, n, (float)vp_cross, st->sb_visible && !st->sb_overlay));

    moved = lnv_wlv_loses_place_(st, &g, &share);
    if (st->fenwick_delta != NULL && (st->fenwick_old || st->fenwick_cols != g.cols)) lnv_wlv_fenwick_free_(ui, st);
    st->fenwick_cols = g.cols;
    st->fenwick_old = false;
    st->laid = g;
    st->scroll_placed = false;
    pos = moved ? lnv_wlv_anchor_pos_(st, &g, share) : st->scroll_pos_d;
    max_s = lnv_wlv_max_scroll_in_(ui, n, st, &g);
    if (pos > max_s) pos = max_s;
    if (pos != st->scroll_pos_d) lnv_wlv_set_scroll_d_(ui, n, st, pos, false);

    /* Rows can be seen where the padding and contentInsets are as well (KI-2084). */
    {
        const double pad_lo = (double)(horiz ? content_rect.x : content_rect.y);
        const double pad_hi = (double)(horiz ? fmaxf(0.0f, n->layout.bounds.w - (content_rect.x + content_rect.w))
                                             : fmaxf(0.0f, n->layout.bounds.h - (content_rect.y + content_rect.h)));
        view_lo = (double)(horiz ? ins.left : ins.top);
        overscan = lnv_wlv_overscan_(ui, n, vp_main);
        keep_lo = st->scroll_pos_d - view_lo - pad_lo - overscan;
        if (keep_lo < 0.0) keep_lo = 0.0;
        keep_hi = st->scroll_pos_d - view_lo + vp_main + pad_hi + overscan;

        first_row = lnv_wlv_row_at_(st, &g, count, keep_lo);
        last_row = lnv_wlv_row_at_(st, &g, count, keep_hi);
        /* Include one extra row at trailing edge if partially visible. */
        if (last_row + 1u < lnv_wlv_rows_(&g, count) && lnv_wlv_offset_of_(st, &g, last_row + 1u) < keep_hi) last_row++;
        /* When measured rows are much smaller than estimatedItemExtent, expand the window using the measured
         * average for unmeasured rows so scrolling settles in a few frames instead of one row per frame (KI-354). */
        if (!(g.fixed > 0.0) && st->avg_measured > 0.0 && st->avg_measured < g.est) {
            uint32_t total_rows = lnv_wlv_rows_(&g, count);
            double avg = fmax(1.0, st->avg_measured);
            uint32_t max_span = LNV_WLV_ITEMS_AHEAD / g.cols;
            if (max_span < 1u) max_span = 1u;
            {
                uint32_t start_r = lnv_wlv_row_at_(st, &g, count, fmax(0.0, st->scroll_pos_d - view_lo - pad_lo));
                double acc = lnv_wlv_offset_of_(st, &g, start_r);
                uint32_t r = start_r;
                while (r + 1u < total_rows && acc < keep_hi && r - first_row + 1u < max_span) {
                    double re = lnv_wlv_row_extent_(st, &g, r);
                    if (st->fenwick_delta == NULL || r >= st->fenwick_len || st->fenwick_delta[r] == 0.0f) {
                        re = fmin(re, avg);
                    }
                    acc += re + g.gap;
                    r++;
                }
                if (r > last_row) last_row = r;
            }
            if (first_row > 0u) {
                uint32_t end_r = (st->goal_tries > 0u && st->goal_index < count)
                                     ? (st->goal_index / g.cols)
                                     : lnv_wlv_row_at_(st, &g, count, st->scroll_pos_d - view_lo + vp_main + pad_hi);
                double need_back = vp_main + pad_lo + pad_hi + overscan;
                double acc = 0.0;
                uint32_t r = end_r;
                if (end_r > last_row) last_row = end_r;
                while (r > 0u && acc < need_back && last_row - r + 1u < max_span) {
                    double re;
                    r--;
                    re = lnv_wlv_row_extent_(st, &g, r);
                    if (st->fenwick_delta == NULL || r >= st->fenwick_len || st->fenwick_delta[r] == 0.0f) {
                        re = fmin(re, avg);
                    }
                    acc += re + g.gap;
                }
                if (r < first_row) first_row = r;
            }
        }
        /* Many small items: first those in view, then as many around them as may be. */
        if (((uint64_t)(last_row - first_row) + 1u) * g.cols > LNV_WLV_ITEMS_AHEAD) {
            uint32_t view_first = lnv_wlv_row_at_(st, &g, count, fmax(0.0, st->scroll_pos_d - view_lo - pad_lo));
            uint32_t view_last = lnv_wlv_row_at_(st, &g, count, st->scroll_pos_d - view_lo + vp_main + pad_hi);
            uint32_t most = LNV_WLV_ITEMS_MAX / g.cols, ahead = LNV_WLV_ITEMS_AHEAD / g.cols, in_view;
            if (view_last - view_first >= most) view_last = view_first + most - 1u;
            in_view = view_last - view_first + 1u;
            ahead = ahead > in_view ? (ahead - in_view) / 2u : 0u;
            if (view_first - first_row > ahead) first_row = view_first - ahead;
            if (last_row - view_last > ahead) last_row = view_last + ahead;
            cut = true;
        }
    }
    first_idx = first_row * g.cols;
    last_idx = count - first_idx > (last_row - first_row + 1u) * g.cols ? (last_row + 1u) * g.cols - 1u : count - 1u;

    vis_est = (last_idx >= first_idx) ? (last_idx - first_idx + 1u) : 1u;
    pool_cap = vis_est * 2u;
    if (pool_cap < 64u) pool_cap = 64u;

    /* RFC-0050 §3: single-column vertical ListView with header_of keeps the top visible group's header realized. */
    use_sticky = (!horiz && !g.grid && st->has_delegate && st->delegate.header_of != NULL);
    if (use_sticky) {
        double vis_s = fmax(0.0, st->scroll_pos_d + st->over);
        top_vis = lnv_wlv_row_at_(st, &g, count, vis_s);
        if (top_vis + 1u < count && lnv_wlv_offset_of_(st, &g, top_vis) + lnv_wlv_row_extent_(st, &g, top_vis) <= vis_s) {
            top_vis++;
        }
        sticky_idx = lnv_wlv_header_of_(ui, st, top_vis);
    }
    extra_sticky = (sticky_idx != LNV_LIST_NO_INDEX && sticky_idx < first_idx);

    st->in_sync_or_flush = true;
    /* Pass 1: mark active entries that remain in [first_idx, last_idx] (or are the stuck header) with matching view_type. */
    for (i = 0u; i < st->active.count; ++i) {
        LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
        bool in_range = (!a->pending_recycle &&
                         ((a->index >= first_idx && a->index <= last_idx) ||
                          (sticky_idx != LNV_LIST_NO_INDEX && a->index == sticky_idx)));
        uint32_t vt = in_range ? lnv_wlv_model_view_type_(st, a->index) : 0u;
        if (in_range && vt == a->view_type) {
            a->keep = true;
        } else {
            a->keep = false;
            if (a->pending_recycle) {
                if (!lnv_wlv_recycle_one_(ui, st, a->view_type, a->node, pool_cap, true, a->key, a->mot_from_reset)) {
                    return;
                }
            } else {
                if (!lnv_wlv_recycle_node_(ui, st, a->view_type, a->node, pool_cap)) return;
            }
        }
    }

    /* Pass 2: build sorted active_tmp for {sticky_idx} U [first_idx, last_idx], reusing kept or pooled nodes. */
    st->active_tmp.count = 0u;
    if (lnv_vec_reserve(&st->active_tmp, (size_t)(last_idx - first_idx + 1u) + (extra_sticky ? 1u : 0u)) != LNV_OK) {
        /* Pass 1 already recycled the entries it did not keep: drop them, or the next frame recycles their
           nodes again and the pool holds them twice. The kept entries stay in index order. */
        size_t w = 0u;
        for (i = 0u; i < st->active.count; ++i) {
            LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
            if (a->keep) {
                a->keep = false;
                *LNV_VEC_AT(&st->active, LnvUiListActive_, w++) = *a;
            }
        }
        st->active.count = w;
        st->in_sync_or_flush = false;
        lnv_uilay_failed_(ui, self->node, LNV_ERR_OUT_OF_MEMORY);
        return;
    }

    /* A header that is above `first_idx`, then the rows. */
    for (idx = extra_sticky ? sticky_idx : first_idx; idx <= last_idx; idx = idx < first_idx ? first_idx : idx + 1u) {
        LnvUiListActive_ *existing = lnv_wlv_find_active_(st, idx);
        LnvUiListActive_ entry;
        bool need_bind = false;
        if (existing != NULL && existing->keep) {
            entry = *existing;
            entry.keep = false;
            entry.mot_kept = true;
            if (st->needs_rebind_all || entry.pending_rebind) {
                if (st->needs_rebind_all) entry.key = lnv_wlv_model_key_(st, idx);
                entry.pending_rebind = false;
                need_bind = true;
            }
        } else {
            uint32_t vt = lnv_wlv_model_view_type_(st, idx);
            LnvNode node;
            LnvResult cr = lnv_wlv_take_node_(ui, st, vt, &node);
            if (cr != LNV_OK || node.id == 0u) {
                lnv_uilay_failed_(ui, self->node, cr);
                continue;
            }
            if (lnv_uitree_attach_internal_(ui, self->node, node) != LNV_OK) {
                uint32_t saved_lay = ui->in_layout_depth;
                ui->in_layout_depth = 0u;
                lnv_node_destroy(ui, node);
                ui->in_layout_depth = saved_lay;
                continue;
            }
            entry.index = idx;
            entry.key = lnv_wlv_model_key_(st, idx);
            entry.view_type = vt;
            entry.node = node;
            entry.extent = (float)lnv_wlv_row_extent_(st, &g, idx / g.cols);
            entry.keep = false;
            entry.pending_recycle = false;
            entry.pending_rebind = false;
            entry.mot_kept = false;
            entry.mot_moved = false;
            entry.mot_from_reset = false;
            need_bind = true;
        }

        if (need_bind) lnv_wlv_bind_node_(ui, st, entry.node, idx);

        /* Sync LNV_STATE_SELECTED on the realized item root only when changed. */
        {
            const LnvUiNode_ *in = lnv_ui_get_node_(ui, entry.node);
            bool want_sel = lnv_wlv_sel_contains_(st, idx);
            if (in != NULL && (((in->states & LNV_STATE_SELECTED) != 0u) != want_sel)) {
                uint32_t saved_lay = ui->in_layout_depth;
                ui->in_layout_depth = 0u;
                st->delegate_depth++; /* a control hears of its state, and must not take the rows away in there */
                (void)lnv_node_set_state(ui, entry.node, LNV_STATE_SELECTED, want_sel);
                st->delegate_depth--;
                ui->in_layout_depth = saved_lay;
            }
        }
        {
            LnvUiNode_ *in = lnv_ui_get_node_(ui, entry.node);
            bool dragged = lnv_uiev_row_dragged_(ui, self->node, idx);
            if (in != NULL && ((in->states & LNV_STATE_DRAGGED) != 0u) != dragged) {
                st->delegate_depth++;
                lnv_uiev_set_managed_state_(ui, in, LNV_STATE_DRAGGED, dragged);
                st->delegate_depth--;
            }
        }

        /* Ensure newly attached / state-changed item subtree has reconciled styles before measure/arrange. */
        st->delegate_depth++; /* property_changed must not take the rows away in here either */
        (void)lnv_uistyle_reconcile_node_ext_(ui, entry.node);
        st->delegate_depth--;

        (void)lnv_vec_push(&st->active_tmp, &entry);
        if (idx == last_idx) break;
    }

    st->needs_rebind_all = false;
    {
        LnvVec swap_v = st->active;
        st->active = st->active_tmp;
        st->active_tmp = swap_v;
    }

    /* Keep realized child sibling order strictly matching ascending row index (for Tab & semantic tree order)
     * via ui_tree.c internal helper (PR #107 follow-up 2). */
    if (st->active.count > 1u) {
        LnvNode next_h;
        next_h.id = 0u;
        for (i = st->active.count; i > 0u; --i) {
            LnvNode cur_h = LNV_VEC_AT(&st->active, LnvUiListActive_, i - 1u)->node;
            lnv_uitree_move_child_before_(ui, self->node, cur_h, next_h);
            next_h = cur_h;
        }
    }

    /* Pass 3: measure each active item & update Fenwick delta in variable-extent mode, compensating
     * scroll_pos_d when newly measured rows above the anchor change its cumulative offset (no viewport jump!). After a
     * jump to other rows there is nothing to keep in place, and the position is the one that was asked for. */
    {
        bool measures = !(g.fixed > 0.0);
        bool track_var_anchor = (measures && st->has_anchor &&
                                 (moved || (st->anchor_index >= first_idx && st->anchor_index <= last_idx)));
        double var_anchor_before = track_var_anchor ? lnv_wlv_offset_of_(st, &g, st->anchor_index / g.cols) : 0.0;
        float across = (float)g.tile, along = (float)g.fixed, highest = 0.0f;
        double frame_sum = 0.0;
        uint32_t frame_rows = 0u;
        size_t row_start = 0u;

        for (i = 0u; i < st->active.count; ++i) {
            LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
            LnvConstraints ic;
            LnvMeasureResult mr;
            size_t k;
            if (horiz) {
                ic.min_width = along;
                ic.max_width = measures ? INFINITY : along;
                ic.min_height = across;
                ic.max_height = across;
            } else {
                ic.min_width = across;
                ic.max_width = across;
                ic.min_height = along;
                ic.max_height = measures ? INFINITY : along;
            }
            {
                LnvUiNode_ *an = lnv_ui_get_node_(ui, a->node);
                if (an != NULL) {
                    mr = lnv_uilay_measure_node_ext_(ui, an, ic);
                } else {
                    memset(&mr, 0, sizeof(mr));
                }
            }
            a->extent = along;
            if (!measures) continue;
            highest = fmaxf(highest, horiz ? mr.size.x : mr.size.y);
            if (i + 1u < st->active.count &&
                LNV_VEC_AT(&st->active, LnvUiListActive_, i + 1u)->index / g.cols == a->index / g.cols) {
                continue;
            }
            /* That was the last item of its row: all of them become as high as the highest. */
            if (highest < 1.0f) highest = (float)g.est;
            for (k = row_start; k <= i; ++k) LNV_VEC_AT(&st->active, LnvUiListActive_, k)->extent = highest;
            lnv_wlv_fenwick_set_delta_(ui, st, a->index / g.cols, (float)((double)highest - g.est), lnv_wlv_rows_(&g, count));
            frame_sum += (double)highest;
            frame_rows++;
            row_start = i + 1u;
            highest = 0.0f;
        }
        if (measures && frame_rows > 0u) st->avg_measured = frame_sum / (double)frame_rows;

        if (track_var_anchor) {
            double var_anchor_after = lnv_wlv_offset_of_(st, &g, st->anchor_index / g.cols);
            double delta = moved ? lnv_wlv_anchor_pos_(st, &g, share) - st->scroll_pos_d : var_anchor_after - var_anchor_before;
            if (fabs(delta) > 1e-4) {
                lnv_wlv_set_scroll_d_(ui, n, st, st->scroll_pos_d + delta, false);
            }
        }
        if (st->goal_tries > 0u && st->goal_index < count) {
            pos = lnv_wlv_pos_for_item_(ui, n, st, st->goal_index, st->goal_align);
            st->goal_tries--;
            if (fabs(pos - st->scroll_pos_d) > 0.5) {
                lnv_wlv_set_scroll_d_(ui, n, st, pos, false);
                st->pending_work = true; /* other rows may be in view now: lay them out with the next frame */
            } else {
                st->goal_tries = 0u;
            }
        }
        /* Rows that are smaller than expected leave a gap: at the end of the view, at its start, or because the whole
         * list has become shorter. The next frame lays out more of them, or scrolls back. */
        max_s = lnv_wlv_max_scroll_in_(ui, n, st, &g);
        {
            bool want_sb = lnv_uisb_wanted_(ui, n, max_s > 0.5);
            if (measures && !cut && !st->sb_overlay && !st->sb_visible && want_sb) {
                /* Did not fit without a classic scrollbar at this viewport/grid config: latch to avoid edge flicker (KI-379). */
                st->sb_latched = true;
                st->sb_latch_horiz = horiz;
                st->sb_latch_main = (float)vp_main;
                st->sb_latch_cross = (float)vp_cross;
                st->sb_latch_ins_main = room.lead + room.trail;
                st->sb_latch_count = count;
                st->sb_latch_geo = g_nobar;
            }
            if (measures && !cut &&
                ((last_idx + 1u < count && lnv_wlv_offset_of_(st, &g, last_row + 1u) < st->scroll_pos_d - view_lo + vp_main) ||
                 (first_row > 0u && lnv_wlv_offset_of_(st, &g, first_row) > st->scroll_pos_d - view_lo) ||
                 (!st->sb_visible && want_sb) ||
                 (st->sb_visible && !want_sb && !st->sb_latched && !st->sb_overlay) ||
                 st->scroll_pos_d > 0.5 + max_s)) {
                st->pending_work = true;
            }
        }
    }

    /* Compute final sticky header placement (including push-out by the next group's header) after Pass 3 measurements. */
    st->sticky_index = LNV_LIST_NO_INDEX;
    st->sticky_node.id = 0u;
    st->sticky_active = false;
    memset(&st->sticky_rect, 0, sizeof(st->sticky_rect));
    if (use_sticky) {
        double vis_s = fmax(0.0, st->scroll_pos_d + st->over);
        uint32_t top_after = lnv_wlv_row_at_(st, &g, count, vis_s);
        LnvUiListActive_ *sa;
        if (top_after + 1u < count && lnv_wlv_offset_of_(st, &g, top_after) + lnv_wlv_row_extent_(st, &g, top_after) <= vis_s) {
            top_after++;
        }
        if (top_after != top_vis) {
            uint32_t new_hdr = lnv_wlv_header_of_(ui, st, top_after);
            if (new_hdr != sticky_idx) {
                if (new_hdr != LNV_LIST_NO_INDEX && lnv_wlv_find_active_(st, new_hdr) == NULL) st->pending_work = true;
                sticky_idx = new_hdr;
            }
        }
        sa = sticky_idx != LNV_LIST_NO_INDEX ? lnv_wlv_find_active_(st, sticky_idx) : NULL;
        if (sa != NULL) {
            double pin_y = (double)(content_rect.y + ins.top);
            double natural_y = pin_y + lnv_wlv_offset_of_(st, &g, sticky_idx) - st->scroll_pos_d - st->over;
            double hdr_ext = (double)sa->extent;
            double placed_y = fmax(natural_y, pin_y);
            uint32_t next_hdr = LNV_LIST_NO_INDEX, k;
            for (k = top_after + 1u; k < count && lnv_wlv_offset_of_(st, &g, k) < vis_s + hdr_ext; ++k) {
                uint32_t hk = lnv_wlv_header_of_(ui, st, k);
                if (hk != LNV_LIST_NO_INDEX && hk != sticky_idx && hk > sticky_idx) {
                    next_hdr = hk;
                    break;
                }
            }
            if (next_hdr != LNV_LIST_NO_INDEX) {
                double next_y = pin_y + lnv_wlv_offset_of_(st, &g, next_hdr) - st->scroll_pos_d - st->over;
                placed_y = fmax(natural_y, fmin(pin_y, next_y - hdr_ext));
            }
            st->sticky_index = sticky_idx;
            st->sticky_node = sa->node;
            st->sticky_rect = lnv_rect(content_rect.x + ins.left, (float)placed_y, (float)g.tile, sa->extent);
            st->sticky_active = (placed_y > natural_y + 1e-3);
        }
    }

    for (i = 0u; i < st->active.count; ++i) {
        const LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
        bool is_stuck = (st->sticky_active && a->index == st->sticky_index);
        LnvRect ir = is_stuck ? st->sticky_rect : lnv_wlv_item_rect_(n, st, &g, horiz, ins, a->index, a->extent);
        LnvUiNode_ *an;
        lnv_widget_arrange_child(self, a->node, ir);
        an = lnv_ui_get_node_(ui, a->node);
        if (an != NULL) {
            if (is_stuck) {
                an->layout_cache.sticky |= (uint8_t)LNV_UI_STICKY_STUCK_;
                n->flags |= (uint16_t)LNV_UI_NODE_FLAG_NONZERO_Z_CHILD;
            } else {
                an->layout_cache.sticky &= (uint8_t)(0xFFu ^ LNV_UI_STICKY_STUCK_);
            }
        }
    }

    lnv_wlv_mot_commit_(ui, st, horiz, g.cols);
    lnv_wlv_capture_anchor_(st, &g);
    st->in_sync_or_flush = false;
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wlv_init_(const LnvWidgetSelf *self)
{
    LnvUi *ui = self->ui;
    LnvUiListViewState_ *st = (LnvUiListViewState_ *)self->state;
    st->ui = ui;
    st->self_node = self->node;
    st->primary_index = LNV_LIST_NO_INDEX;
    st->focused_index = LNV_LIST_NO_INDEX;
    st->goal_index = LNV_LIST_NO_INDEX;
    st->sticky_index = LNV_LIST_NO_INDEX;
    st->sel_keys_complete = true;
    lnv_vec_init(&st->active, ui->alloc, sizeof(LnvUiListActive_), LNV_ALIGNOF(LnvUiListActive_));
    lnv_vec_init(&st->active_tmp, ui->alloc, sizeof(LnvUiListActive_), LNV_ALIGNOF(LnvUiListActive_));
    lnv_vec_init(&st->pools, ui->alloc, sizeof(LnvUiListPoolBucket_), LNV_ALIGNOF(LnvUiListPoolBucket_));
    lnv_vec_init(&st->sel_ranges, ui->alloc, sizeof(LnvUiListRange_), LNV_ALIGNOF(LnvUiListRange_));
    lnv_vec_init(&st->sel_ranges_tmp, ui->alloc, sizeof(LnvUiListRange_), LNV_ALIGNOF(LnvUiListRange_));
    lnv_vec_init(&st->sel_keys, ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    lnv_vec_init(&st->sel_keys_tmp, ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    return lnv_vec_push(&ui->list_views, &self->node);
}

static void lnv_wlv_fini_(const LnvWidgetSelf *self)
{
    LnvUi *ui = self->ui;
    LnvUiListViewState_ *st = (LnvUiListViewState_ *)self->state;
    size_t i;
    if (st->has_model_sub && st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->unsubscribe != NULL) {
        st->model->vtbl->unsubscribe(st->model, st->model_sub_token);
    }
    st->has_model_sub = false;
    st->model = NULL;
    /* Note: realized children were already destroyed by lnv_uitree_reclaim_rec_; only destroy detached pooled nodes! */
    st->active.count = 0u;
    lnv_wlv_destroy_all_pools_(ui, st);
    lnv_wlv_fenwick_free_(ui, st);
    lnv_vec_destroy(&st->active);
    lnv_vec_destroy(&st->active_tmp);
    lnv_vec_destroy(&st->pools);
    lnv_vec_destroy(&st->sel_ranges);
    lnv_vec_destroy(&st->sel_ranges_tmp);
    lnv_vec_destroy(&st->sel_keys);
    lnv_vec_destroy(&st->sel_keys_tmp);

    for (i = 0u; i < ui->list_views.count; ++i) {
        if (LNV_VEC_AT(&ui->list_views, LnvNode, i)->id == self->node.id) {
            if (i + 1u < ui->list_views.count) {
                *LNV_VEC_AT(&ui->list_views, LnvNode, i) = *LNV_VEC_AT(&ui->list_views, LnvNode, ui->list_views.count - 1u);
            }
            ui->list_views.count--;
            break;
        }
    }
}

static LnvMeasureResult lnv_wlv_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvUiListViewState_ *st = (const LnvUiListViewState_ *)self->state;
    LnvMeasureResult res;
    bool horiz;
    double total;
    LnvUiListRoom_ room;
    LnvUiListGeo_ g;
    LnvThickness ins;
    float cross;

    res.size = lnv_vec2(0.0f, 0.0f);
    res.baseline = NAN;
    if (n == NULL) return res;

    horiz = lnv_wlv_is_horizontal_(ui, n);
    ins = lnv_uiscroll_insets_(ui, n);
    cross = horiz ? fmaxf(c.min_height, isfinite(c.max_height) ? c.max_height : 200.0f + ins.top + ins.bottom)
                  : fmaxf(c.min_width, isfinite(c.max_width) ? c.max_width : 240.0f + ins.left + ins.right);
    g = lnv_wlv_geo_for_(ui, n, lnv_wlv_cross_(ui, n, cross, false));
    room = lnv_wlv_room_(ui, n, st);
    total = lnv_wlv_total_extent_(st, &g, st->cached_count) + room.lead + room.trail;
    if (horiz) {
        res.size = lnv_vec2(fmaxf(c.min_width, isfinite(c.max_width) ? c.max_width : (float)fmin(total, 640.0)), cross);
    } else {
        res.size = lnv_vec2(cross, fmaxf(c.min_height, isfinite(c.max_height) ? c.max_height : (float)fmin(total, 480.0)));
    }
    return res;
}

static void lnv_wlv_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiListViewState_ *st = (LnvUiListViewState_ *)self->state;
    if (n == NULL) return;
    lnv_wlv_sync_window_(self, n, st, content_rect);
}

static void lnv_wlv_scroll_bars_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollBars_ *out)
{
    const LnvUiListViewState_ *st = (const LnvUiListViewState_ *)n->widget_state;
    int a = lnv_wlv_is_horizontal_(ui, n) ? 0 : 1;
    out->area[a] = lnv_uiscroll_inside_(lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w,
                                                                        n->layout.bounds.h)),
                                        lnv_uiscroll_insets_(ui, n));
    out->view[a] = a == 0 ? (double)out->area[a].w : (double)out->area[a].h;
    out->shown[a] = st->sb_visible;
    out->overlay = st->sb_overlay;
}

static void lnv_wlv_draw_more_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds, bool over)
{
    const LnvUiListViewState_ *st = (const LnvUiListViewState_ *)n->widget_state;
    LnvPaint sp;
    size_t i;

    if (over) {
        if ((n->states & LNV_STATE_FOCUS_VISIBLE) != 0u) lnv_w_draw_focus_ring_(ui, n, canvas, bounds, lnv_w_node_radii_(ui, n));
        return;
    }

    /* Draw subtle selection highlight behind selected realized rows. */
    sp = lnv_paint_solid(lnv_w_theme_color_(ui, n, "color.list.selected", lnv_color8(219u, 234u, 254u, 255u)));
    for (i = 0u; i < st->active.count; ++i) {
        const LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
        if (lnv_wlv_sel_contains_(st, a->index)) {
            const LnvUiNode_ *in = lnv_ui_get_node_(ui, a->node);
            if (in != NULL && in->layout.has_arranged) {
                float alpha = 1.0f;
                LnvRect dr = lnv_uimotion_drawn_rect_(ui, in, &alpha);
                if (alpha > 0.0f) {
                    if (alpha < 1.0f) lnv_canvas_push_opacity(canvas, alpha);
                    lnv_canvas_fill_rect(canvas, dr, &sp);
                    if (alpha < 1.0f) lnv_canvas_pop(canvas);
                }
            }
        }
    }

    if ((n->states & LNV_STATE_FOCUS_VISIBLE) != 0u && st->focused_index != LNV_LIST_NO_INDEX) {
        /* Draw per-row focus indicator on the focused realized row (crucial in multiple-selection mode). */
        for (i = 0u; i < st->active.count; ++i) {
            const LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
            if (!a->pending_recycle && a->index == st->focused_index) {
                const LnvUiNode_ *in = lnv_ui_get_node_(ui, a->node);
                if (in != NULL && in->layout.has_arranged) {
                    float alpha = 1.0f;
                    LnvRect dr = lnv_uimotion_drawn_rect_(ui, in, &alpha);
                    if (alpha > 0.0f) {
                        LnvPaint fp = lnv_paint_solid(lnv_w_theme_color_(ui, n, "color.focusRing", lnv_color8(37u, 99u, 235u, 255u)));
                        LnvStroke fs;
                        memset(&fs, 0, sizeof(fs));
                        fs.width = 1.5f;
                        fs.align = LNV_STROKE_INSIDE;
                        if (alpha < 1.0f) lnv_canvas_push_opacity(canvas, alpha);
                        lnv_canvas_stroke_rect(canvas, dr, &fs, &fp);
                        if (alpha < 1.0f) lnv_canvas_pop(canvas);
                    }
                }
                break;
            }
        }
    }
}

static uint32_t lnv_wlv_row_for_target_(const LnvUi *ui, const LnvUiListViewState_ *st, LnvNode target)
{
    size_t i;
    for (i = 0u; i < st->active.count; ++i) {
        const LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
        if (a->node.id == target.id || lnv_uiev_is_ancestor_ext_(ui, a->node, target)) {
            return a->index;
        }
    }
    return LNV_LIST_NO_INDEX;
}

static void lnv_wlv_ensure_visible_(LnvUi *ui, LnvUiNode_ *n, LnvUiListViewState_ *st, uint32_t idx,
                                    LnvListScrollAlign align)
{
    LnvNode list_view = n->self_handle;
    double pos = lnv_wlv_pos_for_item_(ui, n, st, idx, align);
    lnv_wlv_set_scroll_d_(ui, n, st, pos, true);
    n = lnv_ui_get_node_(ui, list_view); /* onScroll handlers have run */
    if (n == NULL || n->widget_state == NULL || st->scroll_pos_d != pos) return;
    st->goal_index = idx;
    st->goal_align = align;
    /* Rows of one size are where they should be, unless the list does not know its own size yet. The rows of a grid may
       still get another size with the next layout. */
    st->goal_tries = lnv_wlv_length_(ui, n, LNV_PROP_ITEM_EXTENT) > 0.0 && st->last_viewport_main > 0.0f &&
                     !st->laid.grid && !(lnv_wlv_length_(ui, n, LNV_PROP_MIN_TILE_EXTENT) > 0.0) ? 0u : 4u;
    /* Now, not with a layout that comes much later for another reason, after a resize perhaps. */
    if (st->goal_tries > 0u) lnv_ui_mark_node_dirty_handle_(ui, list_view, LNV_UI_DIRTY_ARRANGE);
}

/* Rows around the goal are measured only now that they can be seen, and that may move it: look again as after a jump. */
static void lnv_wlv_scroll_arrived_(LnvUi *ui, LnvNode list_view)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, list_view);
    LnvUiListViewState_ *st = n != NULL ? (LnvUiListViewState_ *)n->widget_state : NULL;
    if (st == NULL || st->goal_index >= st->cached_count || lnv_wlv_geo_(ui, n, st).fixed > 0.0) return;
    st->goal_tries = 4u;
    lnv_ui_mark_node_dirty_handle_(ui, list_view, LNV_UI_DIRTY_ARRANGE);
}

/* `by` rows further on, in the same column; if the last row ends before it, the last item. */
static uint32_t lnv_wlv_other_row_(uint32_t idx, int64_t by, uint32_t cols, uint32_t count)
{
    int64_t last = (int64_t)((count - 1u) / cols);
    int64_t row = (int64_t)(idx / cols) + by;
    uint64_t to = (uint64_t)(row < 0 ? 0 : (row > last ? last : row)) * cols + idx % cols;
    return to < (uint64_t)count ? (uint32_t)to : count - 1u;
}

/* How many whole rows are in view if `row` is the first of them, or the last one while going back. */
static int64_t lnv_wlv_page_rows_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiListViewState_ *st,
                                  const LnvUiListGeo_ *g, uint32_t row, bool forward)
{
    double avail = lnv_wlv_room_(ui, n, st).avail, top, to;
    uint32_t other;
    if (g->fixed > 0.0) return (int64_t)fmax(1.0, floor((avail + g->gap) / (g->fixed + g->gap)));
    top = lnv_wlv_offset_of_(st, g, row);
    to = forward ? top + avail + g->gap : top + lnv_wlv_row_extent_(st, g, row) - avail;
    other = lnv_wlv_row_at_(st, g, st->cached_count, to);
    if (forward) return other > row ? (int64_t)(other - row) : 1;
    if (lnv_wlv_offset_of_(st, g, other) < to) other++;
    return other < row ? (int64_t)(row - other) + 1 : 1;
}

static bool lnv_wlv_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiListViewState_ *st = (LnvUiListViewState_ *)self->state;
    bool horiz;
    if (n == NULL) return false;
    horiz = lnv_wlv_is_horizontal_(ui, n);

    if (event->type == LNV_UI_EVENT_POINTER_WHEEL && event->input != NULL) {
        /* Either wheel moves a horizontal list, by a part of its width. */
        LnvVec2 view = lnv_uiscroll_wheel_view_(ui, n), wheel;
        if (horiz) view.y = view.x;
        wheel = lnv_uiev_wheel_delta_(event->input, view);
        if (horiz) wheel = lnv_vec2(wheel.x != 0.0f ? wheel.x : wheel.y, 0.0f);
        else wheel.x = 0.0f;
        if (!lnv_uiscroll_add_(ui, self->node, wheel, event->input)) return false;
        event->handled = true;
        return true;
    }

    /* The user means the rows in view, which a model that has changed since the list was brought up to date has under other numbers.
     * That is taken in first; a row that was in view before a RESET is none any more. */
    if ((event->type == LNV_UI_EVENT_POINTER_DOWN || event->type == LNV_UI_EVENT_KEY_DOWN ||
         event->type == LNV_UI_EVENT_DOUBLE_CLICK ||
         (event->type == LNV_UI_EVENT_POINTER_UP && st->single_on_release)) &&
        lnv_wlv_model_is_ahead_(st) && !st->in_sync_or_flush) {
        n = lnv_wlv_catch_up_node_(ui, self->node);
        if (n == NULL) return false;
        st = (LnvUiListViewState_ *)n->widget_state;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        st->single_on_release = false;
        (void)lnv_node_focus(ui, self->node, LNV_FOCUS_POINTER);
        {
            uint32_t row = lnv_wlv_row_for_target_(ui, st, event->target);
            uint32_t mode = lnv_wlv_sel_mode_(ui, n);
            if (row < st->cached_count) {
                bool shift = (event->input->u.pointer.mods & LNV_MOD_SHIFT) != 0u;
                bool ctrl = (event->input->u.pointer.mods & (LNV_MOD_CTRL | LNV_MOD_SUPER)) != 0u;
                (void)lnv_uiev_can_reorder_(ui, n); /* tells the application if it has forgotten something */
                row = lnv_wlv_focus_row_(ui, &n, row);
                event->handled = true;
                if (n == NULL) return true;
                st = (LnvUiListViewState_ *)n->widget_state;
                if (row >= st->cached_count) return true; /* it has gone */
                if (mode == 2u && !shift && !ctrl && event->input->u.pointer.pointer_type != LNV_POINTER_TOUCH &&
                    lnv_wlv_sel_contains_(st, row) && lnv_wlv_sel_count_(st) > 1u) {
                    st->single_on_release = true;
                } else if (mode == 1u || (mode == 2u && !ctrl && !(shift && st->primary_index < st->cached_count))) {
                    lnv_wlv_select_focused_(ui, st);
                } else if (mode == 2u) {
                    if (shift && st->primary_index < st->cached_count) {
                        st->sel_ranges.count = 0u;
                        (void)lnv_wlv_sel_insert_range_(st, st->primary_index, row);
                    } else {
                        if (lnv_wlv_sel_contains_(st, row)) {
                            lnv_wlv_sel_remove_index_(st, row);
                        } else {
                            (void)lnv_wlv_sel_insert_range_(st, row, row);
                            lnv_wlv_make_primary_(st);
                        }
                    }
                    lnv_wlv_sel_snapshot_keys_(st);
                    lnv_wlv_emit_selection_change_(ui, st);
                }
                return true;
            }
        }
        return false;
    }

    if (st->single_on_release && event->input != NULL &&
        (event->type == LNV_UI_EVENT_POINTER_CANCEL ||
         (event->type == LNV_UI_EVENT_POINTER_UP && (event->input->u.pointer.button == LNV_BUTTON_LEFT ||
                                                     event->input->u.pointer.button == LNV_BUTTON_NONE)))) {
        st->single_on_release = false; /* a drag cancels the press, and leaves the rows selected */
        if (event->type == LNV_UI_EVENT_POINTER_UP && st->focused_index < st->cached_count && lnv_wlv_sel_mode_(ui, n) == 2u) {
            lnv_wlv_select_focused_(ui, st);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_DOUBLE_CLICK) {
        uint32_t row = lnv_wlv_row_for_target_(ui, st, event->target);
        if (row < st->cached_count) {
            LnvListItemEventArgs args;
            args.index = row;
            args.key = lnv_wlv_model_key_(st, row);
            (void)lnv_uiev_dispatch_ext_(ui, self->node, LNV_UI_EVENT_ITEM_ACTIVATE, LNV_ROUTING_BUBBLE, &args);
            event->handled = true;
            return true;
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL && st->cached_count > 0u) {
        LnvKey key = event->input->u.key.key;
        LnvKeyMods mods = event->input->u.key.mods;
        bool shift = (mods & LNV_MOD_SHIFT) != 0u;
        bool ctrl = (mods & (LNV_MOD_CTRL | LNV_MOD_SUPER)) != 0u;
        uint32_t mode = lnv_wlv_sel_mode_(ui, n);
        uint32_t cur = (st->focused_index < st->cached_count) ? st->focused_index : 0u;
        uint32_t next = cur;
        bool moved = false;

        if (key == LNV_KEY_DOWN || key == LNV_KEY_UP || key == LNV_KEY_LEFT || key == LNV_KEY_RIGHT) {
            LnvUiListGeo_ g = lnv_wlv_geo_(ui, n, st);
            bool forward = key == LNV_KEY_DOWN || key == LNV_KEY_RIGHT;
            bool along = (key == LNV_KEY_DOWN || key == LNV_KEY_UP) != horiz;
            if (lnv_uiev_reorder_key_(ui, n, &event->input->u.key)) {
                event->handled = true;
                return true;
            }
            if (along) { /* to another row */
                next = lnv_wlv_other_row_(cur, forward ? 1 : -1, g.cols, st->cached_count);
                moved = true;
            } else if (g.grid) {
                if (!horiz && n->layout_cache.direction == 2u) forward = !forward;
                next = forward ? (cur + 1u < st->cached_count ? cur + 1u : cur) : (cur > 0u ? cur - 1u : 0u);
                moved = true;
            }
            if (st->focused_index == LNV_LIST_NO_INDEX) next = 0u;
        } else if (key == LNV_KEY_HOME) {
            next = 0u;
            moved = true;
        } else if (key == LNV_KEY_END) {
            next = st->cached_count - 1u;
            moved = true;
        } else if (key == LNV_KEY_PAGEDOWN || key == LNV_KEY_PAGEUP) {
            LnvUiListGeo_ g = lnv_wlv_geo_(ui, n, st);
            int64_t by = lnv_wlv_page_rows_(ui, n, st, &g, cur / g.cols, key == LNV_KEY_PAGEDOWN);
            next = lnv_wlv_other_row_(cur, key == LNV_KEY_PAGEDOWN ? by : -by, g.cols, st->cached_count);
            moved = true;
        } else if (key == LNV_KEY_RETURN) {
            if (st->focused_index < st->cached_count) {
                LnvListItemEventArgs args;
                args.index = st->focused_index;
                args.key = lnv_wlv_model_key_(st, st->focused_index);
                (void)lnv_uiev_dispatch_ext_(ui, self->node, LNV_UI_EVENT_ITEM_ACTIVATE, LNV_ROUTING_BUBBLE, &args);
                event->handled = true;
                return true;
            }
        } else if (key == LNV_KEY_SPACE && mode == 2u && st->focused_index < st->cached_count) {
            st->single_on_release = false; /* a row that is held as well: what the keys select counts */
            if (ctrl) {
                if (lnv_wlv_sel_contains_(st, st->focused_index)) {
                    lnv_wlv_sel_remove_index_(st, st->focused_index);
                } else {
                    (void)lnv_wlv_sel_insert_range_(st, st->focused_index, st->focused_index);
                }
                lnv_wlv_sel_snapshot_keys_(st);
                lnv_wlv_emit_selection_change_(ui, st);
            } else {
                lnv_wlv_select_focused_(ui, st);
            }
            event->handled = true;
            return true;
        } else if (ctrl && (key == (LnvKey)'a' || key == (LnvKey)'A') && mode == 2u) {
            st->single_on_release = false;
            st->sel_ranges.count = 0u;
            (void)lnv_wlv_sel_insert_range_(st, 0u, st->cached_count - 1u);
            st->primary_index = 0u;
            lnv_wlv_ask_primary_key_(st);
            lnv_wlv_sel_snapshot_keys_(st);
            lnv_wlv_emit_selection_change_(ui, st);
            event->handled = true;
            return true;
        }

        if (moved) {
            next = lnv_wlv_focus_row_(ui, &n, next);
            event->handled = true;
            if (n == NULL) return true;
            st = (LnvUiListViewState_ *)n->widget_state;
            if (next >= st->cached_count) return true; /* it has gone */
            st->single_on_release = false;
            if (mode == 1u) {
                lnv_wlv_select_focused_(ui, st);
            } else if (mode == 2u) {
                if (shift && st->primary_index < st->cached_count) {
                    st->sel_ranges.count = 0u;
                    (void)lnv_wlv_sel_insert_range_(st, st->primary_index, next);
                    lnv_wlv_sel_snapshot_keys_(st);
                    lnv_wlv_emit_selection_change_(ui, st);
                } else if (!ctrl) {
                    lnv_wlv_select_focused_(ui, st);
                }
            }
            lnv_wlv_ensure_visible_(ui, n, st, next, LNV_LIST_SCROLL_NEAREST);
            return true;
        }
    }

    return false;
}

static void lnv_wlv_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiListViewState_ *st = (LnvUiListViewState_ *)self->state;
    if (n == NULL) return;
    if (prop == LNV_PROP_SCROLL_OFFSET) {
        const LnvUiPropEntry_ *p;
        if (st->syncing_scroll_prop) {
            st->syncing_scroll_prop = false;
            return;
        }
        p = lnv_uireg_prop_by_id_(ui, LNV_PROP_SCROLL_OFFSET);
        if (p != NULL) {
            LnvValue v;
            (void)lnv_uiprop_eval_(ui, n, p, &v);
            if (v.type == LNV_VALUE_POINT) {
                bool horiz = lnv_wlv_is_horizontal_(ui, n);
                double pos = (double)(horiz ? v.u.vec2.x : v.u.vec2.y);
                if (pos < 0.0) pos = 0.0;
                if ((float)pos != (float)st->scroll_pos_d) {
                    /* The app wants to be here now, not at the row it asked for before. Keep scroll_pos_d
                     * when a binding merely echoes back the rounded float written by set_scroll_d_ (KI-051). */
                    st->goal_index = LNV_LIST_NO_INDEX;
                    st->goal_tries = 0u;
                    st->scroll_placed = true;
                    st->anchor_stale = true;
                    st->scroll_pos_d = pos;
                }
            }
        }
    } else if (prop == LNV_PROP_ITEM_EXTENT || prop == LNV_PROP_ESTIMATED_ITEM_EXTENT || prop == LNV_PROP_ORIENTATION ||
               prop == LNV_PROP_TILE_ASPECT) {
        /* Until a grid is laid out again its position counts in the old rows, and these tell what is in view. */
        if (st->laid.grid) st->fenwick_old = true;
        else if (st->fenwick_delta != NULL) lnv_wlv_fenwick_free_(ui, st);
    } else if (prop == LNV_PROP_SELECTION_MODE) {
        uint32_t mode = lnv_wlv_sel_mode_(ui, n);
        if (mode == 0u && st->sel_ranges.count > 0u) {
            lnv_wlv_sel_drop_(st);
            lnv_wlv_emit_selection_change_(ui, st);
        } else if (mode == 1u && lnv_wlv_sel_count_(st) > 1u) {
            uint32_t keep = (st->primary_index < st->cached_count) ? st->primary_index
                                                                   : LNV_VEC_AT(&st->sel_ranges, LnvUiListRange_, 0u)->start;
            st->sel_ranges.count = 0u;
            (void)lnv_wlv_sel_insert_range_(st, keep, keep);
            st->primary_index = keep;
            lnv_wlv_ask_primary_key_(st);
            lnv_wlv_sel_snapshot_keys_(st);
            lnv_wlv_emit_selection_change_(ui, st);
        }
    }
}

static LnvResult lnv_wlv_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvUiListViewState_ *st = (const LnvUiListViewState_ *)self->state;
    bool horiz;
    uint32_t sel_mode;
    LnvUiListGeo_ g;
    double total_ext, max_scroll;
    float pct = -1.0f, view_pct = 100.0f;

    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;

    horiz = lnv_wlv_is_horizontal_(ui, n);
    sel_mode = lnv_wlv_sel_mode_(ui, n);
    io_info->set_size = st->cached_count;
    io_info->flags |= horiz ? LNV_SEM_FLAG_HORIZONTAL : LNV_SEM_FLAG_VERTICAL;
    if (sel_mode == 2u) io_info->flags |= LNV_SEM_FLAG_MULTISELECT;

    g = lnv_wlv_geo_(ui, n, st);
    total_ext = lnv_wlv_total_extent_(st, &g, st->cached_count);
    max_scroll = lnv_wlv_max_scroll_(ui, n, st);
    if (max_scroll > 0.0 && st->last_viewport_main > 0.0f) {
        double p = (st->scroll_pos_d / max_scroll) * 100.0;
        double vp_p = (lnv_wlv_room_(ui, n, st).avail / total_ext) * 100.0;
        if (p < 0.0) p = 0.0;
        if (p > 100.0) p = 100.0;
        if (vp_p < 0.0) vp_p = 0.0;
        if (vp_p > 100.0) vp_p = 100.0;
        pct = (float)p;
        view_pct = (float)vp_p;
        io_info->base.actions |= LNV_SEM_ACTION_SCROLL;
    }
    if (horiz) {
        io_info->scroll_h_percent = pct;
        io_info->scroll_h_view_percent = view_pct;
        io_info->scroll_v_percent = -1.0f;
        io_info->scroll_v_view_percent = 100.0f;
    } else {
        io_info->scroll_v_percent = pct;
        io_info->scroll_v_view_percent = view_pct;
        io_info->scroll_h_percent = -1.0f;
        io_info->scroll_h_view_percent = 100.0f;
    }
    return LNV_OK;
}

static LnvResult lnv_wlv_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiListViewState_ *st = (LnvUiListViewState_ *)self->state;
    bool horiz;
    double req_pct;

    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    if (action != LNV_SEM_ACTION_SCROLL) return LNV_ERR_UNSUPPORTED;
    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;
    if (arg == NULL || arg->type != LNV_VALUE_POINT || !isfinite(arg->u.vec2.x) || !isfinite(arg->u.vec2.y)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "ListView semantic SCROLL: expected LNV_VALUE_POINT (h_pct, v_pct)");
    }

    horiz = lnv_wlv_is_horizontal_(ui, n);
    req_pct = horiz ? (double)arg->u.vec2.x : (double)arg->u.vec2.y;
    if (req_pct < 0.0) return LNV_OK; /* axis unchanged */
    if (req_pct > 100.0) req_pct = 100.0;

    lnv_wlv_set_scroll_d_(ui, n, st, (req_pct * 0.01) * lnv_wlv_max_scroll_(ui, n, st), true);
    lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    lnv_uisem_notify_value_(ui, lnv_semantic_id_node(self->node));
    return LNV_OK;
}

static bool lnv_wlv_row_semantic_info_(const LnvUi *ui, const LnvUiNode_ *lv_node, LnvNode row_node,
                                        LnvSemanticInfo *io_info)
{
    const LnvUiListViewState_ *st;
    size_t i;
    uint32_t sel_mode;
    st = (const LnvUiListViewState_ *)lnv_ui_builtin_state_(ui, lv_node, LNV_WIDGET_LIST_VIEW);
    if (st == NULL) return false;
    sel_mode = lnv_wlv_sel_mode_(ui, lv_node);

    for (i = 0u; i < st->active.count; ++i) {
        const LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
        if (a->node.id == row_node.id) {
            io_info->base.role = LNV_ROLE_LIST_ITEM;
            io_info->set_size = st->cached_count;
            io_info->pos_in_set = a->index + 1u;
            if (lnv_wlv_sel_contains_(st, a->index)) {
                io_info->base.states |= LNV_SEM_STATE_SELECTED;
            }
            io_info->base.actions |= LNV_SEM_ACTION_SCROLL_INTO_VIEW;
            if (sel_mode != 0u) {
                io_info->base.actions |= LNV_SEM_ACTION_SELECT;
                if (sel_mode == 2u) io_info->base.actions |= LNV_SEM_ACTION_DESELECT;
            }
            if (lnv_uiev_can_reorder_(ui->self_mut, lv_node)) {
                io_info->base.actions |= LNV_SEM_ACTION_MOVE_BACKWARD | LNV_SEM_ACTION_MOVE_FORWARD;
            }
            return true;
        }
    }
    return false;
}

static LnvResult lnv_wlv_row_semantic_action_(LnvUi *ui, LnvNode lv_node, LnvNode row_node, uint32_t action,
                                               const LnvValue *arg)
{
    LnvUiNode_ *ln;
    LnvUiListViewState_ *st;
    uint32_t row_idx = LNV_LIST_NO_INDEX;
    uint32_t sel_mode;
    size_t i;
    (void)arg;

    /* The row keeps its node, and what is moved or selected has to have its current number in the model (KI-2095). */
    if (action == LNV_SEM_ACTION_MOVE_BACKWARD || action == LNV_SEM_ACTION_MOVE_FORWARD) {
        lnv_wlv_catch_up_(ui);
        ln = lnv_ui_get_node_(ui, lv_node);
    } else {
        ln = lnv_wlv_catch_up_node_(ui, lv_node);
    }
    if (ln == NULL) return LNV_ERR_STALE_HANDLE;
    st = (LnvUiListViewState_ *)lnv_ui_builtin_state_(ui, ln, LNV_WIDGET_LIST_VIEW);
    if (st == NULL) return LNV_ERR_UNSUPPORTED;

    for (i = 0u; i < st->active.count; ++i) {
        const LnvUiListActive_ *a = LNV_VEC_AT(&st->active, LnvUiListActive_, i);
        if (a->node.id == row_node.id) {
            row_idx = a->index;
            break;
        }
    }
    if (row_idx == LNV_LIST_NO_INDEX) return LNV_ERR_NOT_FOUND;

    if (action == LNV_SEM_ACTION_SCROLL_INTO_VIEW) {
        return lnv_list_view_scroll_to_index(ui, lv_node, row_idx, LNV_LIST_SCROLL_NEAREST, false);
    }

    if (action == LNV_SEM_ACTION_MOVE_BACKWARD || action == LNV_SEM_ACTION_MOVE_FORWARD) {
        return lnv_uiev_reorder_action_(ui, ln, row_idx, action);
    }

    sel_mode = lnv_wlv_sel_mode_(ui, ln);
    if (action == LNV_SEM_ACTION_SELECT) {
        if (sel_mode == 0u) return LNV_ERR_PRECONDITION;
        if (sel_mode == 1u) {
            return lnv_list_view_set_selection(ui, lv_node, &row_idx, 1u);
        }
        /* Multi-select: add row_idx to current selection set. */
        if (!lnv_wlv_sel_contains_(st, row_idx)) {
            LnvResult r = lnv_wlv_sel_insert_range_(st, row_idx, row_idx);
            if (r != LNV_OK) return r;
            st->primary_index = row_idx;
            lnv_wlv_ask_primary_key_(st);
            (void)lnv_wlv_focus_row_(ui, &ln, st->primary_index);
            if (ln == NULL) return LNV_ERR_STALE_HANDLE;
            st = (LnvUiListViewState_ *)ln->widget_state;
            lnv_wlv_sel_snapshot_keys_(st);
            lnv_wlv_emit_selection_change_(ui, st);
        }
        return lnv_ui_get_node_(ui, lv_node) != NULL ? LNV_OK : LNV_ERR_STALE_HANDLE;
    }
    if (action == LNV_SEM_ACTION_DESELECT) {
        if (sel_mode != 2u) return LNV_ERR_UNSUPPORTED;
        if (lnv_wlv_sel_contains_(st, row_idx)) {
            lnv_wlv_sel_remove_index_(st, row_idx);
            if (st->primary_index == row_idx) {
                st->primary_index = st->sel_ranges.count > 0u
                                        ? LNV_VEC_AT(&st->sel_ranges, LnvUiListRange_, 0u)->start
                                        : LNV_LIST_NO_INDEX;
                lnv_wlv_ask_primary_key_(st);
            }
            lnv_wlv_sel_snapshot_keys_(st);
            lnv_wlv_emit_selection_change_(ui, st);
        }
        return lnv_ui_get_node_(ui, lv_node) != NULL ? LNV_OK : LNV_ERR_STALE_HANDLE;
    }
    return LNV_ERR_UNSUPPORTED;
}

/* ==== Rows for ui_reorder.c ================================================================== */

static void lnv_wlv_rows_info_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiRows_ *out)
{
    const LnvUiListViewState_ *st = (const LnvUiListViewState_ *)n->widget_state;
    LnvUiListGeo_ g = lnv_wlv_geo_(ui, n, st);
    out->model = st->model;
    out->count = st->cached_count;
    out->ahead = lnv_wlv_model_is_ahead_(st) || st->taking_in;
    out->across = g.cols;
    out->mode = lnv_wlv_sel_mode_(ui, n);
    out->focused = st->focused_index;
    out->grid = g.grid;
    out->horizontal = lnv_wlv_is_horizontal_(ui, n);
    out->gap = (float)(g.grid ? g.cross_gap : g.gap);
    out->area = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h); /* rows are seen in the padding as well */
    out->sticky_top = st->sticky_active ? (st->sticky_rect.y + st->sticky_rect.h) : 0.0f;
}

static LnvResult lnv_wlv_rows_selected_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec *out)
{
    const LnvUiListViewState_ *st = (const LnvUiListViewState_ *)n->widget_state;
    (void)ui;
    return st->sel_ranges.count > 0u ? lnv_vec_push_n(out, st->sel_ranges.data, st->sel_ranges.count) : LNV_OK;
}

static bool lnv_wlv_rows_is_selected_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row)
{
    (void)ui;
    return lnv_wlv_sel_contains_((const LnvUiListViewState_ *)n->widget_state, row);
}

static uint32_t lnv_wlv_rows_at_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 point)
{
    const LnvUiListViewState_ *st = (const LnvUiListViewState_ *)n->widget_state;
    LnvUiListGeo_ g;
    LnvThickness ins;
    double x, y, main, col;
    bool horiz;
    uint64_t row;
    if (st->sticky_active && st->sticky_index < st->cached_count && lnv_rect_contains(st->sticky_rect, point)) {
        return st->sticky_index;
    }
    g = lnv_wlv_geo_(ui, n, st);
    ins = lnv_uiscroll_insets_(ui, n);
    x = (double)(point.x - st->last_content.x - ins.left);
    y = (double)(point.y - st->last_content.y - ins.top);
    horiz = lnv_wlv_is_horizontal_(ui, n);
    main = (horiz ? x : y) + st->scroll_pos_d;
    col = floor(((horiz ? y : x) + g.cross_gap * 0.5) / (g.tile + g.cross_gap));
    if (st->cached_count == 0u || main >= lnv_wlv_total_extent_(st, &g, st->cached_count)) return st->cached_count;
    col = fmin(fmax(col, 0.0), (double)(g.cols - 1u));
    if (!horiz && n->layout_cache.direction == 2u) col = (double)(g.cols - 1u) - col;
    row = (uint64_t)lnv_wlv_row_at_(st, &g, st->cached_count, main + g.gap * 0.5) * g.cols + (uint32_t)col;
    return row < st->cached_count ? (uint32_t)row : st->cached_count;
}

static uint32_t lnv_wlv_rows_of_node_(const LnvUi *ui, const LnvUiNode_ *n, LnvNode node)
{
    return lnv_wlv_row_for_target_(ui, (const LnvUiListViewState_ *)n->widget_state, node);
}

static LnvRect lnv_wlv_rows_rect_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row)
{
    const LnvUiListViewState_ *st = (const LnvUiListViewState_ *)n->widget_state;
    LnvUiListGeo_ g;
    if (st->sticky_active && row == st->sticky_index) return st->sticky_rect;
    g = lnv_wlv_geo_(ui, n, st);
    return lnv_wlv_item_rect_(n, st, &g, lnv_wlv_is_horizontal_(ui, n), lnv_uiscroll_insets_(ui, n), row,
                              (float)lnv_wlv_row_extent_(st, &g, row / g.cols));
}

static void lnv_wlv_rows_show_(LnvUi *ui, LnvNode list, uint32_t row)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, list);
    if (n != NULL) lnv_wlv_ensure_visible_(ui, n, (LnvUiListViewState_ *)n->widget_state, row, LNV_LIST_SCROLL_NEAREST);
}

static LnvResult lnv_wlv_rows_make_(LnvUi *ui, LnvNode list, uint32_t row, float width, LnvVec *out, LnvVec2 *out_size)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, list);
    LnvUiListViewState_ *st = n != NULL ? (LnvUiListViewState_ *)n->widget_state : NULL;
    LnvUiRowPart_ part;
    LnvUiNode_ *made;
    LnvResult r;
    if (st == NULL || !st->has_delegate || st->model == NULL || row >= st->cached_count) return LNV_ERR_PRECONDITION;
    memset(&part, 0, sizeof(part));
    part.rect = lnv_wlv_rows_rect_(ui, n, row);
    part.rect.x = part.rect.y = 0.0f;
    if (!lnv_wlv_geo_(ui, n, st).grid && !lnv_wlv_is_horizontal_(ui, n)) part.rect.w = fminf(part.rect.w, width);
    *out_size = lnv_vec2(part.rect.w, part.rect.h);
    st->delegate_depth++; /* the model must not take the delegate away in there, which makes the row next */
    part.tag = lnv_wlv_model_view_type_(st, row);
    st->delegate_depth--;
    r = lnv_vec_reserve(out, out->count + 1u);
    if (r == LNV_OK) r = lnv_wlv_take_node_(ui, st, (uint32_t)part.tag, &part.node);
    if (r != LNV_OK || part.node.id == 0u) return r;
    (void)lnv_vec_push(out, &part);
    if (lnv_ui_get_node_(ui, list) == NULL || st->model == NULL || row >= st->cached_count) return LNV_ERR_PRECONDITION;
    lnv_wlv_bind_node_(ui, st, part.node, row);
    made = lnv_ui_get_node_(ui, part.node);
    if (made != NULL) lnv_uiev_set_managed_state_(ui, made, LNV_STATE_SELECTED | LNV_STATE_DRAGGED, false); /* from the pool */
    return LNV_OK;
}

static void lnv_wlv_rows_unmake_(LnvUi *ui, LnvNode list, const LnvUiRowPart_ *part)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, list);
    if (n != NULL) (void)lnv_wlv_recycle_node_(ui, (LnvUiListViewState_ *)n->widget_state, (uint32_t)part->tag, part->node, 64u);
}

const LnvUiRowsHooks_ lnv_uidrag_rows_list_view_ = {
    lnv_wlv_rows_info_, lnv_wlv_rows_selected_, lnv_wlv_rows_is_selected_, lnv_wlv_rows_at_, lnv_wlv_rows_of_node_,
    lnv_wlv_rows_rect_, lnv_wlv_rows_show_,     lnv_wlv_rows_make_,        lnv_wlv_rows_unmake_,
    NULL, NULL, NULL, NULL, NULL, NULL
};

static const LnvUiCallbacksSem_ lnv_cb_list_view_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wlv_init_,
    lnv_wlv_fini_,
    lnv_wlv_measure_,
    lnv_wlv_arrange_,
    NULL,
    lnv_wlv_event_,
    NULL,
    lnv_wlv_prop_changed_,
    NULL,
    NULL,
    lnv_wlv_sem_info_,
    lnv_wlv_sem_action_,
    NULL,
    NULL
};

static const LnvUiClassHooks_ lnv_hooks_list_view_ = {true, NULL, NULL, NULL, lnv_wlv_scroll_range_, lnv_wlv_scroll_by_,
                                                       lnv_wlv_scroll_arrived_, lnv_wlv_scroll_bars_, NULL, NULL, NULL, NULL, NULL, NULL,
                                                       lnv_wlv_draw_more_, NULL};

static const LnvUiListHooks_ lnv_kind_list_view_ = {lnv_wlv_flush_models_, lnv_wlv_catch_up_, lnv_wlv_needs_frame_, lnv_wlv_row_semantic_info_,
                                                    lnv_wlv_row_semantic_action_};

LnvResult lnv_ui_register_widget_list_view(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_list_view_, &lnv_cb_list_view_,
                                             sizeof(LnvUiListViewState_), LNV_ALIGNOF(LnvUiListViewState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_LIST_VIEW, &lnv_hooks_list_view_);
    if (r == LNV_OK) ui->kind.list_view = &lnv_kind_list_view_;
    return r;
}

/* ==== Public ListView APIs (RFC-0014 §3.2) =================================================== */

static LnvResult lnv_wlv_get_state_(const LnvUi *ui, LnvNode list_view, const char *fn, LnvUiNode_ **out_node,
                                    LnvUiListViewState_ **out_st)
{
    LnvUiNode_ *n;
    LnvUiListViewState_ *st;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, fn);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, list_view);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    st = (LnvUiListViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_LIST_VIEW);
    if (st == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: node is not a ListView", fn);
    }
    if (out_node != NULL) *out_node = n;
    if (out_st != NULL) *out_st = st;
    return LNV_OK;
}

static LnvResult lnv_wlv_set_model_(LnvUi *ui, LnvNode list_view, LnvListModel *model)
{
    LnvUiNode_ *n = NULL;
    LnvUiListViewState_ *st = NULL;
    LnvListModel *old;
    uint64_t tok = 0u, old_tok;
    uint32_t count = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_list_view_set_model");
    if (r != LNV_OK) return r;
    r = lnv_wlv_get_state_(ui, list_view, "lnv_list_view_set_model", &n, &st);
    if (r != LNV_OK || n == NULL || st == NULL) return r != LNV_OK ? r : LNV_ERR_INVALID_ARGUMENT;
    if (st->delegate_depth > 0u) {
        /* The list view is walking its rows around this callback; recycling them all here corrupted the walk. */
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_list_view_set_model: called from a delegate callback of the same list view");
    }
    if (model != NULL && (model->vtbl == NULL || model->vtbl->size < sizeof(LnvListModelVtbl) ||
                          model->vtbl->count == NULL || model->vtbl->subscribe == NULL ||
                          model->vtbl->unsubscribe == NULL)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_list_view_set_model: invalid LnvListModelVtbl");
    }

    if (model != NULL && st->has_model_sub && st->model == model) {
        /* The same again, to have it read anew: a model that keeps a single listener would drop the new one with the old. */
        r = lnv_wlv_set_model_(ui, list_view, NULL);
        if (r == LNV_OK) r = lnv_wlv_get_state_(ui, list_view, "lnv_list_view_set_model", &n, &st);
        if (r != LNV_OK) return r;
    }
    /* As with the other views: the new model first, so that the list keeps the old one if it refuses, and the old one hears
     * of it last. The application can set a model in each of these calls, and the list then has one or the other. */
    if (model != NULL) {
        r = model->vtbl->subscribe(model, lnv_wlv_on_model_changed_, st, &tok);
        if (r != LNV_OK) return r;
    }
    lnv_wlv_mot_clear_(ui, st);
    st->mot_last_scroll = 0.0;
    if (!lnv_wlv_recycle_all_active_(ui, st, false)) {
        if (model != NULL && tok != 0u) model->vtbl->unsubscribe(model, tok);
        return LNV_ERR_STALE_HANDLE;
    }
    if (model != NULL) {
        count = model->vtbl->count(model);
        if (count > LNV_LIST_MAX_ITEMS) count = LNV_LIST_MAX_ITEMS;
    }
    old = st->has_model_sub ? st->model : NULL;
    old_tok = st->model_sub_token;
    st->model = model;
    st->model_sub_token = tok;
    st->has_model_sub = model != NULL;
    st->pending_count = 0u;
    st->pending_reset = false;
    st->pending_work = false;
    st->pending_sel_event = false;
    st->single_on_release = false;
    lnv_wlv_tell_drag_(st, NULL);
    lnv_wlv_fenwick_free_(ui, st);
    st->sb_latched = false;
    lnv_wlv_sel_drop_(st);
    st->focused_index = LNV_LIST_NO_INDEX;
    st->focused_key = 0u;
    st->sticky_index = LNV_LIST_NO_INDEX;
    st->sticky_node.id = 0u;
    st->sticky_active = false;
    st->sticky_bad_logged = false;
    st->has_anchor = false;
    st->late_keys = 0u;
    st->scroll_pos_d = 0.0;
    st->cached_count = count;
    st->needs_rebind_all = true;
    lnv_uiscroll_stop_(ui, list_view);
    lnv_wlv_set_scroll_d_(ui, n, st, 0.0, false);
    lnv_ui_mark_node_dirty_handle_(ui, list_view,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER |
                                       LNV_UI_DIRTY_SEMANTICS);
    if (old != NULL) old->vtbl->unsubscribe(old, old_tok);
    return LNV_OK;
}

LnvResult lnv_list_view_set_model(LnvUi *ui, LnvNode list_view, LnvListModel *model)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, list_view, lnv_wlv_set_model_(ui, list_view, model)) : r;
}

static LnvResult lnv_wlv_set_delegate_(LnvUi *ui, LnvNode list_view, const LnvListViewDelegate *delegate)
{
    LnvUiNode_ *n = NULL;
    LnvUiListViewState_ *st = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_list_view_set_delegate");
    if (r != LNV_OK) return r;
    r = lnv_wlv_get_state_(ui, list_view, "lnv_list_view_set_delegate", &n, &st);
    if (r != LNV_OK || n == NULL || st == NULL) return r != LNV_OK ? r : LNV_ERR_INVALID_ARGUMENT;
    if (st->delegate_depth > 0u) {
        /* The list view is walking its rows around this callback; recycling them all here corrupted the walk. */
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_list_view_set_delegate: called from a delegate callback of the same list view");
    }
    if (delegate != NULL &&
        (!LNV_DESC_HAS(delegate, LnvListViewDelegate, user) || delegate->create_item == NULL || delegate->bind_item == NULL)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_list_view_set_delegate: invalid delegate");
    }

    if (ui->drag != NULL) ui->drag->hooks->rows_unmake(ui, list_view);
    lnv_wlv_mot_clear_(ui, st);
    st->sticky_index = LNV_LIST_NO_INDEX;
    st->sticky_node.id = 0u;
    st->sticky_active = false;
    st->sticky_bad_logged = false;
    st->sb_latched = false;
    st->delegate_depth++;
    if (!lnv_wlv_recycle_all_active_(ui, st, true)) return LNV_ERR_STALE_HANDLE;
    lnv_wlv_destroy_all_pools_(ui, st);
    st->delegate_depth--;
    memset(&st->delegate, 0, sizeof(st->delegate));
    if (delegate != NULL) {
        st->delegate.size = (uint32_t)sizeof(LnvListViewDelegate);
        st->delegate.create_item = delegate->create_item;
        st->delegate.bind_item = delegate->bind_item;
        st->delegate.unbind_item = delegate->unbind_item;
        st->delegate.user = delegate->user;
        if (LNV_DESC_HAS(delegate, LnvListViewDelegate, header_of)) st->delegate.header_of = delegate->header_of;
        st->has_delegate = true;
    } else {
        st->has_delegate = false;
    }
    st->needs_rebind_all = true;
    lnv_ui_mark_node_dirty_handle_(ui, list_view,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER |
                                       LNV_UI_DIRTY_SEMANTICS);
    return LNV_OK;
}

LnvResult lnv_list_view_set_delegate(LnvUi *ui, LnvNode list_view, const LnvListViewDelegate *delegate)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, list_view, lnv_wlv_set_delegate_(ui, list_view, delegate)) : r;
}

static LnvResult lnv_wlv_scroll_to_index_(LnvUi *ui, LnvNode list_view, uint32_t index, LnvListScrollAlign align,
                                          bool animate)
{
    LnvUiNode_ *n = NULL;
    LnvUiListViewState_ *st = NULL;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_list_view_scroll_to_index");
    if (r != LNV_OK) return r;
    r = lnv_wlv_get_state_(ui, list_view, "lnv_list_view_scroll_to_index", &n, &st);
    if (r != LNV_OK || n == NULL || st == NULL) return r != LNV_OK ? r : LNV_ERR_INVALID_ARGUMENT;
    if (align > LNV_LIST_SCROLL_END || index >= st->cached_count) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_list_view_scroll_to_index: invalid index or align");
    }

    if (animate) {
        bool horiz = lnv_wlv_is_horizontal_(ui, n);
        double d = lnv_wlv_pos_for_item_(ui, n, st, index, align) - st->scroll_pos_d;
        st->goal_index = index;
        st->goal_align = align;
        if (lnv_uiscroll_to_(ui, list_view, horiz ? d : 0.0, horiz ? 0.0 : d, true)) {
            return LNV_OK;
        }
    }
    lnv_wlv_ensure_visible_(ui, n, st, index, align);
    return LNV_OK;
}

LnvResult lnv_list_view_scroll_to_index(LnvUi *ui, LnvNode list_view, uint32_t index, LnvListScrollAlign align,
                                        bool animate)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, list_view,
                                                 lnv_wlv_scroll_to_index_(ui, list_view, index, align, animate)) : r;
}

static LnvResult lnv_wlv_set_selection_(LnvUi *ui, LnvNode list_view, const uint32_t *indices, uint32_t count)
{
    LnvUiNode_ *n = NULL;
    LnvUiListViewState_ *st = NULL;
    uint32_t mode, i;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_list_view_set_selection");
    if (r != LNV_OK) return r;
    r = lnv_wlv_get_state_(ui, list_view, "lnv_list_view_set_selection", &n, &st);
    if (r != LNV_OK || n == NULL || st == NULL) return r != LNV_OK ? r : LNV_ERR_INVALID_ARGUMENT;
    if (lnv_wlv_model_is_ahead_(st) && !st->in_sync_or_flush) {
        n = lnv_wlv_catch_up_node_(ui, list_view);
        if (n == NULL) return LNV_ERR_STALE_HANDLE;
        st = (LnvUiListViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_LIST_VIEW);
        if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    }
    if (count > 0u && indices == NULL) return LNV_ERR_INVALID_ARGUMENT;

    mode = lnv_wlv_sel_mode_(ui, n);
    if (mode == 0u && count > 0u) return LNV_ERR_PRECONDITION;
    if (mode == 1u && count > 1u) return LNV_ERR_INVALID_ARGUMENT;

    for (i = 0u; i < count; ++i) {
        if (indices[i] >= st->cached_count) return LNV_ERR_INVALID_ARGUMENT;
    }

    st->single_on_release = false; /* that is what counts, also in a handler of the press */
    lnv_wlv_sel_drop_(st); /* and its keys, or a model that changes when it is asked for one would bring it back */
    if (count == 1u) {
        r = lnv_wlv_sel_insert_range_(st, indices[0], indices[0]);
        if (r != LNV_OK) return r;
        st->primary_index = indices[0];
        lnv_wlv_ask_primary_key_(st);
    } else if (count > 1u) {
        size_t bytes = 0u;
        uint32_t *sorted;
        uint32_t rs, re;
        if (lnv_mul_overflow_size((size_t)count, sizeof(uint32_t), &bytes)) return LNV_ERR_LIMIT_EXCEEDED;
        sorted = (uint32_t *)lnv_alloc(ui->alloc, bytes, LNV_ALIGNOF(uint32_t));
        if (sorted == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memcpy(sorted, indices, bytes);
        qsort(sorted, count, sizeof(uint32_t), lnv_wlv_u32_cmp_);
        rs = sorted[0];
        re = sorted[0];
        /* `st->sel_ranges` was just cleared and merged runs are strictly ascending and disjoint: append in O(1) (KI-2083). */
        for (i = 1u; i < count; ++i) {
            if (sorted[i] == re || sorted[i] - re == 1u) {
                re = sorted[i];
            } else {
                LnvUiListRange_ nr;
                nr.start = rs;
                nr.end = re;
                r = lnv_vec_push(&st->sel_ranges, &nr);
                if (r != LNV_OK) {
                    lnv_free(ui->alloc, sorted, bytes, LNV_ALIGNOF(uint32_t));
                    return r;
                }
                rs = sorted[i];
                re = sorted[i];
            }
        }
        {
            LnvUiListRange_ nr;
            nr.start = rs;
            nr.end = re;
            r = lnv_vec_push(&st->sel_ranges, &nr);
        }
        lnv_free(ui->alloc, sorted, bytes, LNV_ALIGNOF(uint32_t));
        if (r != LNV_OK) return r;
        st->primary_index = indices[count - 1u];
        lnv_wlv_ask_primary_key_(st);
    }

    lnv_wlv_sel_snapshot_keys_(st);
    lnv_wlv_emit_selection_change_(ui, st);
    lnv_node_invalidate_render(ui, list_view);
    return LNV_OK;
}

LnvResult lnv_list_view_set_selection(LnvUi *ui, LnvNode list_view, const uint32_t *indices, uint32_t count)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, list_view, lnv_wlv_set_selection_(ui, list_view, indices, count)) : r;
}

static LnvResult lnv_wlv_clear_selection_(LnvUi *ui, LnvNode list_view)
{
    LnvUiListViewState_ *st = NULL;
    LnvResult r;
    bool had;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_list_view_clear_selection");
    if (r != LNV_OK) return r;
    r = lnv_wlv_get_state_(ui, list_view, "lnv_list_view_clear_selection", NULL, &st);
    if (r != LNV_OK || st == NULL) return r != LNV_OK ? r : LNV_ERR_INVALID_ARGUMENT;
    had = (st->sel_ranges.count > 0u);
    st->single_on_release = false;
    lnv_wlv_sel_drop_(st);
    if (had) {
        lnv_wlv_emit_selection_change_(ui, st);
        lnv_node_invalidate_render(ui, list_view);
    }
    return LNV_OK;
}

LnvResult lnv_list_view_clear_selection(LnvUi *ui, LnvNode list_view)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, list_view, lnv_wlv_clear_selection_(ui, list_view)) : r;
}

bool lnv_list_view_is_selected(const LnvUi *ui, LnvNode list_view, uint32_t index)
{
    LnvUiListViewState_ *st = NULL;
    if (lnv_wlv_get_state_(ui, list_view, "lnv_list_view_is_selected", NULL, &st) != LNV_OK || st == NULL) return false;
    return lnv_wlv_sel_contains_(st, index);
}

uint32_t lnv_list_view_selected_count(const LnvUi *ui, LnvNode list_view)
{
    LnvUiListViewState_ *st = NULL;
    if (lnv_wlv_get_state_(ui, list_view, "lnv_list_view_selected_count", NULL, &st) != LNV_OK || st == NULL) return 0u;
    return lnv_wlv_sel_count_(st);
}

uint32_t lnv_list_view_selected_indices(const LnvUi *ui, LnvNode list_view, uint32_t *out_indices, uint32_t max)
{
    LnvUiListViewState_ *st = NULL;
    uint32_t total, written = 0u;
    size_t i;
    if (lnv_wlv_get_state_(ui, list_view, "lnv_list_view_selected_indices", NULL, &st) != LNV_OK || st == NULL) return 0u;
    total = lnv_wlv_sel_count_(st);
    if (out_indices == NULL || max == 0u) return total;
    for (i = 0u; i < st->sel_ranges.count && written < max; ++i) {
        const LnvUiListRange_ *r = LNV_VEC_AT(&st->sel_ranges, LnvUiListRange_, i);
        uint32_t k;
        for (k = r->start; k <= r->end && written < max; ++k) {
            out_indices[written++] = k;
            if (k == r->end) break;
        }
    }
    return total;
}

uint32_t lnv_list_view_focused_index(const LnvUi *ui, LnvNode list_view)
{
    LnvUiListViewState_ *st = NULL;
    if (lnv_wlv_get_state_(ui, list_view, "lnv_list_view_focused_index", NULL, &st) != LNV_OK || st == NULL) {
        return LNV_LIST_NO_INDEX;
    }
    return st->focused_index;
}
