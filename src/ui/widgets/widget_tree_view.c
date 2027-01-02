/*
 * Lunivect UI Pro - Virtualized TreeView widget (100k+ nodes, incremental expand/collapse,
 * iterative cycle & depth guard, item recycling, keyboard & semantic support; T5-UI-06, RFC-0023 §2.4).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <string.h>

typedef struct LnvWtvPoolSlot_ {
    uint32_t view_type;
    LnvNode node;
    bool in_use;
    bool keep;
    bool bound_valid;
    bool bound_dirty;
    uint64_t bound_id;
    uint32_t bound_index;
    uint32_t bound_depth;
    uint32_t bound_parity;
    bool bound_expanded;
    bool bound_has_children;
    bool bound_selected;
    bool bound_is_primary;
    bool bound_focused;
} LnvWtvPoolSlot_;

typedef struct LnvWtvWalkFrame_ {
    uint64_t parent_id;
    uint32_t depth;
    uint32_t child_idx;
    uint32_t child_count;
} LnvWtvWalkFrame_;

typedef struct LnvUiTreeViewState_ {
    LnvTreeModel *model;
    uint64_t model_token;
    LnvTreeViewDelegate delegate;
    bool has_delegate;

    LnvHashMapU64 expanded_set; /* node_id -> 1 */
    LnvHashMapU64 selected_set; /* node_id -> 1 */
    uint64_t primary_selected;
    uint64_t anchor_node_id;

    LnvWtvRow_ *rows;
    uint32_t row_count;
    uint32_t row_cap;

    LnvWtvPoolSlot_ *pool;
    uint32_t pool_count;
    uint32_t pool_cap;
    uint32_t max_rows; /* LNV_TREE_MAX_VISIBLE_ROWS, fewer in tests */

    LnvNode self_node;
    LnvUi *self_ui;
    uint64_t model_gen;
    uint64_t struct_version;
    int32_t hovered_row;
    float last_viewport_h;
    bool tree_dirty;
    bool needs_rebind_all;
    bool bound_rtl; /* the direction the rows were bound for */
    bool never_rests_logged; /* said once per tree (lnv_wtv_rebuild_) */
    bool sb_visible;
    bool sb_overlay;
    bool single_on_release; /* pressed on one of several that are selected: only that one, if nobody drags */
    uint8_t last_focus_ring_mode; /* 0=none, 1=row, 2=outer (for deterministic focus-ring tests) */

    /* Row motion tracking (RFC-0047; no-op when ui->motion == NULL). */
    LnvRect last_content;
    double mot_last_scroll;
    bool mot_batch_open;
    bool mot_had_reset;
    uint32_t pool_lock_depth; /* > 0 while unbinding/destroying pool rows: set_model/set_delegate refuse */
    double scroll_y_d;
    bool syncing_scroll_prop;
} LnvUiTreeViewState_;

/* `from_y`: what is at the top edge of the view; negative while the rows begin further down. */
static void lnv_wtv_row_range_(double from_y, float view_h, float row_h, uint32_t row_count,
                               uint32_t *out_first, uint32_t *out_last)
{
    double sy = isfinite(from_y) ? from_y : 0.0;
    double vh = (isfinite(view_h) && view_h > 0.0f) ? (double)view_h : 0.0;
    double rh = (isfinite(row_h) && row_h > 0.0f) ? (double)row_h : 1.0;
    double f_d = floor(sy / rh);
    double l_d = ceil((sy + vh) / rh) + 1.0;
    *out_first = (!isfinite(f_d) || f_d <= 0.0) ? 0u
                 : (f_d >= (double)row_count ? row_count : (uint32_t)f_d);
    *out_last = (!isfinite(l_d) || l_d <= 0.0) ? 0u
                : (l_d >= (double)row_count ? row_count : (uint32_t)l_d);
}

static uint32_t lnv_wtv_selection_mode_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_SELECTION_MODE);
    LnvValue v;
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_ENUM) return v.u.bits;
    }
    return 1u; /* single */
}

static float lnv_wtv_scroll_y_prop_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_SCROLL_OFFSET);
    if (pe != NULL && n != NULL) {
        LnvValue sv;
        (void)lnv_uiprop_eval_(ui, n, pe, &sv);
        if (sv.type == LNV_VALUE_POINT && isfinite(sv.u.vec2.y) && sv.u.vec2.y > 0.0f) {
            return sv.u.vec2.y;
        }
    }
    return 0.0f;
}

static double lnv_wtv_scroll_y_d_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiTreeViewState_ *st = n != NULL ? (const LnvUiTreeViewState_ *)n->widget_state : NULL;
    double sy = st != NULL ? st->scroll_y_d : 0.0;
    if (n != NULL && n->first_anim_slot != LNV_UI_ANIM_SLOT_NONE) {
        float py = lnv_wtv_scroll_y_prop_(ui, n);
        if (py != (float)sy) sy = (double)py;
    }
    return sy;
}

static bool lnv_wtv_write_scroll_prop_(LnvUi *ui, LnvNode tree_view, LnvUiTreeViewState_ *st, LnvVec2 offset)
{
    const LnvUiNode_ *n2;
    bool ok;
    st->syncing_scroll_prop = true;
    ok = lnv_uiscroll_write_(ui, tree_view, offset);
    n2 = lnv_ui_get_node_(ui, tree_view);
    if (n2 == NULL || n2->widget_state == NULL) return false;
    ((LnvUiTreeViewState_ *)n2->widget_state)->syncing_scroll_prop = false;
    return ok;
}

static float lnv_wtv_float_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop_id, float fallback);

static double lnv_wtv_max_scroll_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiTreeViewState_ *st = (const LnvUiTreeViewState_ *)n->widget_state;
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    float item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
    float vp_h = (st->last_viewport_h > 0.0f) ? st->last_viewport_h : n->layout.bounds.h;
    return lnv_uiscroll_max_((double)st->row_count * (double)item_ext, (double)ins.top + (double)ins.bottom, (double)vp_h);
}

/* What contentInsets leave of the height of the view. */
static float lnv_wtv_avail_h_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiTreeViewState_ *st = (const LnvUiTreeViewState_ *)n->widget_state;
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    float vp_h = (st->last_viewport_h > 0.0f) ? st->last_viewport_h : n->layout.bounds.h;
    return fmaxf(0.0f, vp_h - ins.top - ins.bottom);
}

/* Where the rows are while nothing is scrolled, in the box `box` of the widget. */
static LnvRect lnv_wtv_rows_rect_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect box)
{
    return lnv_uiscroll_inside_(lnv_w_content_rect_(n, box), lnv_uiscroll_insets_(ui, n));
}

static void lnv_wtv_set_scroll_y_(LnvUi *ui, LnvNode tree_view, const LnvUiNode_ *n, double next_y)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)n->widget_state;
    double cur_y = lnv_wtv_scroll_y_d_(ui, n);
    double max_y = lnv_wtv_max_scroll_(ui, n);
    LnvScrollEventArgs sa;
    lnv_uiscroll_moved_(ui, tree_view);
    if (!isfinite(next_y)) return;
    if (next_y < 0.0) next_y = 0.0;
    if (next_y > max_y) next_y = max_y;
    if (fabs(next_y - cur_y) <= 1e-4) return;
    st->scroll_y_d = next_y;
    if (!lnv_wtv_write_scroll_prop_(ui, tree_view, st, lnv_vec2(0.0f, (float)next_y))) {
        n = lnv_ui_get_node_(ui, tree_view);
        if (n != NULL && n->widget_state != NULL) {
            st = (LnvUiTreeViewState_ *)n->widget_state;
            st->scroll_y_d = cur_y;
        }
        return;
    }
    n = lnv_ui_get_node_(ui, tree_view);
    if (n == NULL || n->widget_state == NULL) return;
    st = (LnvUiTreeViewState_ *)n->widget_state;
    sa.offset = lnv_vec2(0.0f, (float)st->scroll_y_d);
    sa.delta = lnv_vec2(0.0f, (float)(st->scroll_y_d - cur_y));
    lnv_ui_mark_node_dirty_handle_(ui, tree_view, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    (void)lnv_uiev_dispatch_ext_(ui, tree_view, LNV_UI_EVENT_SCROLL, LNV_ROUTING_BUBBLE, &sa);
}

static void lnv_wtv_scroll_range_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollRange_ *io_range)
{
    double max_y = lnv_wtv_max_scroll_(ui, n);
    double cur_y = lnv_wtv_scroll_y_d_(ui, n);
    if (cur_y > max_y) cur_y = max_y;
    io_range->back[1] = cur_y;
    io_range->forward[1] = max_y - cur_y;
}

static void lnv_wtv_scroll_by_(LnvUi *ui, LnvNode tree_view, const double *delta)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, tree_view);
    double max_y, cur_y;
    if (n == NULL) return;
    max_y = lnv_wtv_max_scroll_(ui, n);
    cur_y = lnv_wtv_scroll_y_d_(ui, n);
    lnv_wtv_set_scroll_y_(ui, tree_view, n, (cur_y > max_y ? max_y : cur_y) + delta[1]);
}

static void lnv_wtv_ensure_row_visible_(LnvUi *ui, LnvNode tree_view, LnvUiTreeViewState_ *st,
                                        const LnvUiNode_ *n, uint32_t row_idx)
{
    float item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
    float vp_h = (st->last_viewport_h > 0.0f) ? st->last_viewport_h : n->layout.bounds.h;
    double cur_y = lnv_wtv_scroll_y_d_(ui, n);
    double top = (double)row_idx * (double)item_ext;
    double bot = top + (double)item_ext;
    if (vp_h <= 0.0f) return;
    lnv_wtv_set_scroll_y_(ui, tree_view, n,
                          lnv_uiscroll_nearest_(cur_y, top, bot, (double)lnv_wtv_avail_h_(ui, n)));
}

static int32_t lnv_wtv_find_visible_(const LnvUiTreeViewState_ *st, uint64_t node_id);
static LnvResult lnv_wtv_rebuild_all_atomic_(LnvUi *ui, LnvUiTreeViewState_ *st);

static void lnv_wtv_emit_selection_change_(LnvUi *ui, LnvNode tree_view, LnvUiTreeViewState_ *st)
{
    LnvListSelectionEventArgs args;
    int32_t vis = -1;
    if (st->tree_dirty) {
        if (lnv_wtv_rebuild_all_atomic_(ui, st) == LNV_OK && st->primary_selected != 0ull) {
            vis = lnv_wtv_find_visible_(st, st->primary_selected);
        }
    } else if (st->primary_selected != 0ull) {
        vis = lnv_wtv_find_visible_(st, st->primary_selected);
    }
    args.primary_index = (vis >= 0) ? (uint32_t)vis : LNV_LIST_NO_INDEX;
    args.selected_count = (uint32_t)lnv_hashmap_u64_count(&st->selected_set);
    (void)lnv_uiev_dispatch_ext_(ui, tree_view, LNV_UI_EVENT_SELECTION_CHANGE, LNV_ROUTING_BUBBLE, &args);
}

static LnvResult lnv_wtv_select_range_(LnvUi *ui, LnvNode tree_view, LnvUiTreeViewState_ *st,
                                       uint32_t from_idx, uint32_t to_idx, uint64_t primary_id)
{
    uint32_t lo = from_idx < to_idx ? from_idx : to_idx;
    uint32_t hi = from_idx > to_idx ? from_idx : to_idx;
    uint32_t i;
    LnvHashMapU64 next;
    LnvResult r;
    if (hi >= st->row_count) return LNV_ERR_INVALID_ARGUMENT;
    st->single_on_release = false;
    lnv_hashmap_u64_init(&next, ui->alloc);
    for (i = lo; i <= hi; ++i) {
        r = lnv_hashmap_u64_set(&next, st->rows[i].node_id, 1ull);
        if (r != LNV_OK) {
            lnv_hashmap_u64_destroy(&next);
            return r;
        }
    }
    lnv_hashmap_u64_destroy(&st->selected_set);
    st->selected_set = next;
    st->primary_selected = primary_id;
    lnv_wtv_emit_selection_change_(ui, tree_view, st);
    lnv_ui_mark_node_dirty_handle_(ui, tree_view, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    return LNV_OK;
}

static LnvResult lnv_wtv_toggle_selected_(LnvUi *ui, LnvNode tree_view, LnvUiTreeViewState_ *st,
                                          uint64_t node_id)
{
    uint64_t dummy = 0ull;
    if (node_id == LNV_TREE_ROOT_ID) return LNV_ERR_INVALID_ARGUMENT;
    st->single_on_release = false;
    if (lnv_hashmap_u64_get(&st->selected_set, node_id, &dummy)) {
        (void)lnv_hashmap_u64_remove(&st->selected_set, node_id, &dummy);
        if (st->primary_selected == node_id) {
            size_t cur = 0u;
            uint64_t k = 0ull, v = 0ull;
            st->primary_selected = lnv_hashmap_u64_next(&st->selected_set, &cur, &k, &v) ? k : 0ull;
        }
    } else {
        LnvResult r = lnv_hashmap_u64_set(&st->selected_set, node_id, 1ull);
        if (r != LNV_OK) return r;
        st->primary_selected = node_id;
        st->anchor_node_id = node_id;
    }
    lnv_wtv_emit_selection_change_(ui, tree_view, st);
    lnv_ui_mark_node_dirty_handle_(ui, tree_view, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    return LNV_OK;
}

/* `node_id` has been pressed without a key. If it is selected with others, these stay until the button is up: the user may want to
 * drag them. false: it is not selected. */
static bool lnv_wtv_press_selected_(LnvUi *ui, LnvNode tree_view, LnvUiTreeViewState_ *st, uint64_t node_id)
{
    uint64_t dummy = 0ull;
    if (!lnv_hashmap_u64_get(&st->selected_set, node_id, &dummy)) return false;
    st->primary_selected = node_id;
    st->single_on_release = true;
    lnv_ui_mark_node_dirty_handle_(ui, tree_view, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    return true;
}

static LnvResult lnv_wtv_resolve_(const LnvUi *ui, LnvNode node, LnvUiTreeViewState_ **out_st,
                                  const LnvUiNode_ **out_n)
{
    const LnvUiNode_ *n;
    LnvUiTreeViewState_ *st;
    LnvResult r;
    if (ui == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    st = (LnvUiTreeViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_TREE_VIEW);
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (out_st != NULL) *out_st = st;
    if (out_n != NULL) *out_n = n;
    return LNV_OK;
}

/* The same for a function that changes something. */
static LnvResult lnv_wtv_resolve_mutable_(LnvUi *ui, LnvNode node, const char *fn,
                                          LnvUiTreeViewState_ **out_st, const LnvUiNode_ **out_n)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_check_mutable_(ui, fn);
    return r == LNV_OK ? lnv_wtv_resolve_(ui, node, out_st, out_n) : r;
}

static float lnv_wtv_float_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop_id, float fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop_id);
    LnvValue v;
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) return v.u.f;
    }
    return fallback;
}

static bool lnv_wtv_model_has_children_(const LnvTreeModel *m, uint64_t node_id)
{
    if (m == NULL || m->vtbl == NULL) return false;
    if (m->vtbl->has_children != NULL) return m->vtbl->has_children(m, node_id);
    if (m->vtbl->child_count != NULL) return m->vtbl->child_count(m, node_id) > 0u;
    return false;
}

static LnvResult lnv_wtv_rows_ensure_(const LnvAllocator *alloc, uint32_t max_rows, LnvWtvRow_ **arr, uint32_t *cap,
                                      uint32_t need)
{
    uint32_t next_cap;
    LnvWtvRow_ *next;
    if (need > max_rows) return LNV_ERR_LIMIT_EXCEEDED;
    if (need <= *cap) return LNV_OK;
    next_cap = (*cap == 0u) ? 64u : *cap;
    while (next_cap < need) {
        if (next_cap > max_rows / 2u) {
            next_cap = max_rows;
            break;
        }
        next_cap *= 2u;
    }
    next = (LnvWtvRow_ *)lnv_realloc(alloc, *arr, (size_t)*cap * sizeof(LnvWtvRow_),
                                     (size_t)next_cap * sizeof(LnvWtvRow_), LNV_ALIGNOF(LnvWtvRow_));
    if (next == NULL) return LNV_ERR_OUT_OF_MEMORY;
    *arr = next;
    *cap = next_cap;
    return LNV_OK;
}

static LNV_UI_NOINLINE_ void lnv_wtv_mot_push_pool_(LnvUi *ui, const LnvUiTreeViewState_ *st, uint32_t flags)
{
    uint32_t p;
    for (p = 0u; p < st->pool_count; ++p) {
        if (st->pool[p].in_use && st->pool[p].node.id != 0u) {
            ui->motion->hooks->row_put(ui, st->self_node, st->pool[p].node, st->pool[p].bound_id,
                                       st->pool[p].bound_index, flags);
        }
    }
}

static LNV_UI_NOINLINE_ void lnv_wtv_mot_begin_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTreeViewState_ *st, bool is_reset)
{
    if (ui->motion == NULL || n == NULL || !n->layout.has_arranged) return;
    if (is_reset) st->mot_had_reset = true;
    if (!ui->motion->hooks->rows_open(ui, st->self_node, st->last_content,
                                      LNV_MOT_OPEN_KEYS | (is_reset ? LNV_MOT_OPEN_RESET : 0u))) {
        return;
    }
    st->mot_batch_open = true;
    st->mot_had_reset = is_reset;
    lnv_wtv_mot_push_pool_(ui, st, 0u);
}

static LNV_UI_NOINLINE_ void lnv_wtv_mot_on_rebuild_(LnvUi *ui, const LnvUiTreeViewState_ *st,
                                                     const LnvWtvRow_ *next, uint32_t next_count)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, st->self_node);
    uint32_t v0, v1;
    if (ui->motion == NULL || !st->mot_batch_open || next == NULL || next_count == 0u || n == NULL) return;
    /* The rows that can be seen, whatever is there now: there may have been few of them. */
    lnv_wtv_row_range_(lnv_wtv_scroll_y_d_(ui, n), st->last_viewport_h, fmaxf(8.0f, lnv_wtv_float_prop_(ui, n, LNV_PROP_ITEM_EXTENT, 28.0f)),
                       next_count, &v0, &v1);
    v0 = v0 > 2u ? v0 - 2u : 0u;
    v1 = next_count - v1 > 4u ? v1 + 4u : next_count;
    if (v1 > v0) ui->motion->hooks->rows_mark(ui, st->self_node, 1u, st->rows, st->row_count, next + v0, v1 - v0);
}

static LNV_UI_NOINLINE_ void lnv_wtv_mot_commit_(LnvUi *ui, LnvUiTreeViewState_ *st, double cur_scroll)
{
    double ds = st->mot_last_scroll - cur_scroll;
    st->mot_last_scroll = cur_scroll;
    if (ui->motion == NULL) { st->mot_batch_open = st->mot_had_reset = false; return; }
    if (st->mot_batch_open) {
        lnv_wtv_mot_push_pool_(ui, st, LNV_MOT_ROW_AFTER);
        st->mot_batch_open = st->mot_had_reset = false;
    }
    ui->motion->hooks->rows_end(ui, st->self_node, st->last_content, 1u, 0.0f, fabs(ds) > 1e-4 ? (float)ds : 0.0f);
}

static LNV_UI_NOINLINE_ void lnv_wtv_mot_clear_(LnvUi *ui, LnvUiTreeViewState_ *st)
{
    st->mot_batch_open = st->mot_had_reset = false;
    if (ui->motion != NULL) ui->motion->hooks->rows_end(ui, st->self_node, st->last_content, 0u, 0.0f, 0.0f);
}

/* Returns false if the application has destroyed the tree meanwhile. */
static bool lnv_wtv_unbind_slots_(LnvUi *ui, LnvUiTreeViewState_ *st, bool only_unkept)
{
    uint32_t i;
    LnvNode self_h = st->self_node;
    uint32_t saved_lay = ui->in_layout_depth;
    bool live = true;
    st->pool_lock_depth++;
    ui->in_layout_depth = 0u;
    for (i = 0u; live && i < st->pool_count; ++i) {
        if (st->pool[i].in_use && (!only_unkept || !st->pool[i].keep)) {
            LnvNode item_h = st->pool[i].node;
            uint64_t bound_id = st->pool[i].bound_id;
            uint32_t eflags = ((st->pool[i].bound_depth > 255u ? 255u : st->pool[i].bound_depth) << 8) |
                              (st->pool[i].bound_has_children ? LNV_MOT_ROW_HAS_KIDS : 0u) |
                              (st->pool[i].bound_expanded ? LNV_MOT_ROW_EXPANDED : 0u) |
                              (st->mot_had_reset ? LNV_MOT_EXIT_RESET : 0u);
            bool exited = false;
            st->pool[i].in_use = false;
            st->pool[i].keep = false;
            st->pool[i].bound_valid = false;
            st->pool[i].bound_dirty = false;
            st->pool[i].bound_id = 0ull;
            if (st->has_delegate && st->delegate.unbind_item != NULL) {
                st->delegate.unbind_item(ui, item_h, bound_id, st->delegate.user);
            }
            live = lnv_ui_get_node_(ui, self_h) != NULL;
            if (live && ui->motion != NULL && st->mot_batch_open &&
                lnv_ui_get_node_(ui, item_h) != NULL &&
                (st->mot_had_reset || lnv_wtv_find_visible_(st, bound_id) < 0)) {
                exited = ui->motion->hooks->row_exit(ui, self_h, item_h, bound_id, eflags);
                /* row_exit destroys item_h and fires FOCUS_LOST, which may destroy the tree. */
                live = lnv_ui_get_node_(ui, self_h) != NULL;
                if (exited && live && i < st->pool_count && st->pool[i].node.id == item_h.id) {
                    st->pool[i].node.id = 0u;
                }
            }
            if (!exited && lnv_ui_get_node_(ui, item_h) != NULL) {
                (void)lnv_node_set_enum(ui, item_h, LNV_PROP_VISIBILITY, 2u); /* collapsed */
            }
            live = lnv_ui_get_node_(ui, self_h) != NULL;
        }
    }
    if (live) st->pool_lock_depth--;
    ui->in_layout_depth = saved_lay;
    return live;
}

static bool lnv_wtv_unbind_all_pool_(LnvUi *ui, LnvUiTreeViewState_ *st)
{
    return lnv_wtv_unbind_slots_(ui, st, false);
}

/* The tree has no rows already when the application hears of it, which may do anything to the tree. */
static void lnv_wtv_destroy_pool_(LnvUi *ui, LnvUiTreeViewState_ *st)
{
    LnvNode self_h = st->self_node;
    LnvWtvPoolSlot_ *pool = st->pool;
    const LnvTreeViewDelegate delegate = st->delegate;
    const bool unbind = st->has_delegate && delegate.unbind_item != NULL;
    const uint32_t count = st->pool_count, cap = st->pool_cap, saved_lay = ui->in_layout_depth;
    uint32_t i;
    LnvUiNode_ *n;
    st->pool_lock_depth++;
    st->pool = NULL;
    st->pool_count = 0u;
    st->pool_cap = 0u;
    ui->in_layout_depth = 0u;
    for (i = 0u; i < count && unbind; ++i) {
        if (pool[i].in_use) delegate.unbind_item(ui, pool[i].node, pool[i].bound_id, delegate.user);
    }
    ui->in_layout_depth = saved_lay;
    for (i = 0u; i < count; ++i) {
        if (pool[i].node.id == 0u) continue;
        lnv_uitree_detach_internal_(ui, pool[i].node);
        (void)lnv_node_destroy(ui, pool[i].node);
    }
    if (pool != NULL) lnv_free(ui->alloc, pool, (size_t)cap * sizeof(LnvWtvPoolSlot_), LNV_ALIGNOF(LnvWtvPoolSlot_));
    n = lnv_ui_get_node_(ui, self_h);
    if (n != NULL && n->widget_state != NULL) {
        ((LnvUiTreeViewState_ *)n->widget_state)->pool_lock_depth--;
    }
}

/* Iterative DFS subtree expansion with cycle & max-depth protection (RFC-0023 §2.4). LNV_ERR_LIMIT_EXCEEDED: there are more
 * rows than a tree can have, and `*out_rows` are the first of them. */
static LnvResult lnv_wtv_collect_subtree_(const LnvAllocator *alloc, const LnvUiTreeViewState_ *st,
                                          uint64_t root_id, uint32_t root_depth,
                                          const uint64_t *initial_ancestors, uint32_t initial_anc_count,
                                          LnvWtvRow_ **out_rows, uint32_t *out_count, uint32_t *out_cap)
{
    const LnvTreeModel *m = st->model;
    LnvWtvWalkFrame_ *stack = NULL;
    uint64_t *ancestors = NULL;
    uint32_t sp = 0u, i;
    LnvResult status = LNV_OK;

    *out_rows = NULL;
    *out_count = 0u;
    *out_cap = 0u;
    if (m == NULL || m->vtbl == NULL || m->vtbl->child_count == NULL || m->vtbl->child_id == NULL) {
        return LNV_OK;
    }

    stack = (LnvWtvWalkFrame_ *)lnv_alloc(alloc, (size_t)LNV_TREE_MAX_DEPTH * sizeof(LnvWtvWalkFrame_),
                                          LNV_ALIGNOF(LnvWtvWalkFrame_));
    ancestors = (uint64_t *)lnv_alloc(alloc, (size_t)(LNV_TREE_MAX_DEPTH + 1u) * sizeof(uint64_t),
                                      LNV_ALIGNOF(uint64_t));
    if (stack == NULL || ancestors == NULL) {
        if (stack != NULL) lnv_free(alloc, stack, (size_t)LNV_TREE_MAX_DEPTH * sizeof(LnvWtvWalkFrame_), LNV_ALIGNOF(LnvWtvWalkFrame_));
        if (ancestors != NULL) lnv_free(alloc, ancestors, (size_t)(LNV_TREE_MAX_DEPTH + 1u) * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
        return LNV_ERR_OUT_OF_MEMORY;
    }

    for (i = 0u; i < initial_anc_count && i < LNV_TREE_MAX_DEPTH; ++i) {
        ancestors[i] = initial_ancestors[i];
    }

    if (root_depth >= LNV_TREE_MAX_DEPTH) {
        lnv_free(alloc, stack, (size_t)LNV_TREE_MAX_DEPTH * sizeof(LnvWtvWalkFrame_), LNV_ALIGNOF(LnvWtvWalkFrame_));
        lnv_free(alloc, ancestors, (size_t)(LNV_TREE_MAX_DEPTH + 1u) * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
        return LNV_ERR_INVALID_DATA;
    }

    stack[0].parent_id = root_id;
    stack[0].depth = root_depth;
    stack[0].child_idx = 0u;
    stack[0].child_count = m->vtbl->child_count(m, root_id);
    ancestors[root_depth] = root_id;
    sp = 1u;

    /* In each of its functions the application can give the tree another model and free this one: then nothing more is
     * asked, and the caller, who sees that, reads the other one. */
    while (sp > 0u && st->model == m) {
        LnvWtvWalkFrame_ *fr = &stack[sp - 1u];
        uint64_t cid;
        uint32_t d;
        bool is_cycle = false;
        bool has_kids, is_exp;
        uint64_t dummy = 0ull;

        if (fr->child_idx >= fr->child_count) {
            --sp;
            continue;
        }
        cid = m->vtbl->child_id(m, fr->parent_id, fr->child_idx);
        fr->child_idx++;
        if (st->model != m) break;
        if (cid == LNV_TREE_ROOT_ID) {
            status = LNV_ERR_INVALID_DATA;
            continue;
        }
        d = fr->depth;
        for (i = 0u; i <= d; ++i) {
            if (ancestors[i] == cid) {
                is_cycle = true;
                break;
            }
        }
        if (is_cycle) {
            status = LNV_ERR_INVALID_DATA;
            continue;
        }

        has_kids = lnv_wtv_model_has_children_(m, cid);
        if (st->model != m) break;
        is_exp = has_kids && lnv_hashmap_u64_get(&st->expanded_set, cid, &dummy);

        {
            const LnvResult r = lnv_wtv_rows_ensure_(alloc, st->max_rows, out_rows, out_cap, *out_count + 1u);
            if (r != LNV_OK) {
                status = r;
                break;
            }
        }
        (*out_rows)[*out_count].node_id = cid;
        (*out_rows)[*out_count].depth = d;
        (*out_rows)[*out_count].pos_in_set = fr->child_idx; /* already incremented above -> 1-based */
        (*out_rows)[*out_count].set_size = fr->child_count;
        (*out_rows)[*out_count].has_children = has_kids;
        (*out_rows)[*out_count].expanded = is_exp;
        (*out_count)++;

        if (is_exp) {
            if (d + 1u >= LNV_TREE_MAX_DEPTH) {
                status = LNV_ERR_INVALID_DATA;
                continue;
            }
            ancestors[d + 1u] = cid;
            stack[sp].parent_id = cid;
            stack[sp].depth = d + 1u;
            stack[sp].child_idx = 0u;
            stack[sp].child_count = m->vtbl->child_count(m, cid);
            sp++;
        }
    }

    lnv_free(alloc, stack, (size_t)LNV_TREE_MAX_DEPTH * sizeof(LnvWtvWalkFrame_), LNV_ALIGNOF(LnvWtvWalkFrame_));
    lnv_free(alloc, ancestors, (size_t)(LNV_TREE_MAX_DEPTH + 1u) * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    return status;
}

static void lnv_wtv_free_rows_(const LnvAllocator *alloc, LnvWtvRow_ *rows, uint32_t cap)
{
    if (rows != NULL) lnv_free(alloc, rows, (size_t)cap * sizeof(LnvWtvRow_), LNV_ALIGNOF(LnvWtvRow_));
}

/* Reads all rows from the model, which can change meanwhile (one that loads its nodes when it is asked for them), or be
 * given up for another one. Then it is read again; if that finds no end, `tree_dirty` stays for the next update.
 * `atomic`: after an error the rows are as before. */
static LnvResult lnv_wtv_rebuild_(LnvUi *ui, LnvUiTreeViewState_ *st, bool atomic)
{
    LnvResult r = LNV_OK;
    bool changed = false;
    uint32_t tries;
    for (tries = 0u; tries < 4u; ++tries) {
        LnvWtvRow_ *next = NULL;
        uint32_t next_count = 0u, next_cap = 0u;
        const LnvTreeModel *model = st->model;
        const uint64_t ver = st->struct_version;
        st->tree_dirty = false;
        r = lnv_wtv_collect_subtree_(ui->alloc, st, LNV_TREE_ROOT_ID, 0u, NULL, 0u, &next, &next_count, &next_cap);
        if (st->struct_version != ver) st->tree_dirty = true;
        if (st->model != model || r == LNV_ERR_OUT_OF_MEMORY || (atomic && r != LNV_OK)) {
            lnv_wtv_free_rows_(ui->alloc, next, next_cap);
            st->tree_dirty = true;
            if (st->model == model) break;
        } else {
            lnv_wtv_mot_on_rebuild_(ui, st, next, next_count);
            lnv_wtv_free_rows_(ui->alloc, st->rows, st->row_cap);
            st->rows = next;
            st->row_count = next_count;
            st->row_cap = next_cap;
            st->struct_version++;
            changed = true;
        }
        if (!st->tree_dirty) break;
    }
    if (changed && ui->drag != NULL) ui->drag->hooks->nodes_changed(ui, st->self_node);
    if (tries == 4u && !st->never_rests_logged) {
        st->never_rests_logged = true;
        LNV_LOG_WARNF(ui->ctx, "ui", "TreeView: the model has said %u times running that it changed while it was read; it may only "
                      "do so when something has changed, or the UI is drawn all the time", (unsigned)tries);
    }
    return r;
}

static LnvResult lnv_wtv_rebuild_all_atomic_(LnvUi *ui, LnvUiTreeViewState_ *st)
{
    return lnv_wtv_rebuild_(ui, st, true);
}

static LnvResult lnv_wtv_rebuild_all_(LnvUi *ui, LnvUiTreeViewState_ *st)
{
    return lnv_wtv_rebuild_(ui, st, false);
}

static int32_t lnv_wtv_find_visible_(const LnvUiTreeViewState_ *st, uint64_t node_id)
{
    uint32_t i;
    for (i = 0u; i < st->row_count; ++i) {
        if (st->rows[i].node_id == node_id) return (int32_t)i;
    }
    return -1;
}

static void lnv_wtv_model_changed_(LnvUiTreeViewState_ *st, const LnvTreeChange *change)
{
    LnvUiNode_ *n;
    st->model_gen++;
    st->struct_version++;
    if (change != NULL && change->kind == LNV_TREE_CHANGE_NODE_UPDATE) {
        uint32_t i;
        if (change->count == 0u) {
            for (i = 0u; i < st->pool_count; ++i) {
                if (st->pool[i].in_use && st->pool[i].bound_id == change->parent_id) {
                    st->pool[i].bound_dirty = true;
                }
            }
        } else if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->child_id != NULL) {
            const LnvTreeModel *model = st->model;
            uint32_t k;
            for (k = 0u; k < change->count && st->model == model; ++k) {
                uint64_t cid = model->vtbl->child_id(model, change->parent_id, change->index + k);
                for (i = 0u; i < st->pool_count; ++i) {
                    if (st->pool[i].in_use && st->pool[i].bound_id == cid) {
                        st->pool[i].bound_dirty = true;
                    }
                }
            }
        }
    } else {
        lnv_wtv_mot_begin_(st->self_ui, lnv_ui_get_node_(st->self_ui, st->self_node), st,
                           change == NULL || change->kind == LNV_TREE_CHANGE_RESET);
        st->needs_rebind_all = true; /* a node may be gone and another one here under its id */
    }
    /* A node may have become one with children, or stopped being one. The rows are compared one by one afterwards, so
     * that reading them again binds nothing that has stayed the same. */
    st->tree_dirty = true;
    n = lnv_ui_get_node_(st->self_ui, st->self_node);
    if (n != NULL) {
        lnv_ui_mark_node_dirty_(st->self_ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    }
}

static void lnv_wtv_on_model_changed_(void *user, const LnvTreeChange *change)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)user;
    LnvUi *ui = st != NULL ? st->self_ui : NULL;
    if (ui == NULL || lnv_ui_begin_call_(ui) != LNV_OK) return;
    lnv_wtv_model_changed_(st, change);
    (void)lnv_ui_end_call_(ui, LNV_OK);
}

/* Reads the rows if they are not what the model has now. Without memory those that were there stay, but the model may not know
 * their nodes any more: nobody asks it for them then. */
static bool lnv_wtv_rows_are_there_(LnvUi *ui, LnvUiTreeViewState_ *st)
{
    return !st->tree_dirty || lnv_wtv_rebuild_all_(ui, st) != LNV_ERR_OUT_OF_MEMORY;
}

/* In the layout: if not, this update says so, and the next one reads them (a node that could not be measured stays marked). */
static bool lnv_wtv_rows_for_layout_(LnvUi *ui, LnvUiTreeViewState_ *st)
{
    const LnvNode self = st->self_node;
    if (lnv_wtv_rows_are_there_(ui, st)) return true;
    lnv_uilay_failed_(ui, self, LNV_ERR_OUT_OF_MEMORY);
    return false;
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wtv_init_(const LnvWidgetSelf *self)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)self->state;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->self_node = self->node;
    st->self_ui = self->ui;
    st->hovered_row = -1;
    st->max_rows = LNV_TREE_MAX_VISIBLE_ROWS;
    st->delegate = lnv_tree_view_delegate_default();
    lnv_hashmap_u64_init(&st->expanded_set, self->ui->alloc);
    lnv_hashmap_u64_init(&st->selected_set, self->ui->alloc);
    return LNV_OK;
}

static void lnv_wtv_fini_(const LnvWidgetSelf *self)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)self->state;
    if (st == NULL) return;
    if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->unsubscribe != NULL &&
        st->model_token != 0ull) {
        st->model->vtbl->unsubscribe(st->model, st->model_token);
        st->model_token = 0ull;
    }
    if (st->pool != NULL) {
        lnv_free(self->ui->alloc, st->pool, (size_t)st->pool_cap * sizeof(LnvWtvPoolSlot_), LNV_ALIGNOF(LnvWtvPoolSlot_));
    }
    if (st->rows != NULL) {
        lnv_free(self->ui->alloc, st->rows, (size_t)st->row_cap * sizeof(LnvWtvRow_), LNV_ALIGNOF(LnvWtvRow_));
    }
    lnv_hashmap_u64_destroy(&st->expanded_set);
    lnv_hashmap_u64_destroy(&st->selected_set);
}

static LnvMeasureResult lnv_wtv_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    float item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(self->ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
    LnvThickness ins = lnv_uiscroll_insets_(self->ui, n);
    LnvMeasureResult m;
    lnv_ui_icon_mark_needed_(self->ui, "chevron-down");
    lnv_ui_icon_mark_needed_(self->ui, "chevron-left");
    lnv_ui_icon_mark_needed_(self->ui, "chevron-right");
    if (st != NULL) (void)lnv_wtv_rows_for_layout_(self->ui, st);
    m.size.x = isfinite(c.max_width) ? c.max_width : 320.0f + ins.left + ins.right;
    m.size.y = isfinite(c.max_height) ? c.max_height : fminf(400.0f, (float)(st ? st->row_count : 0u) * item_ext +
                                                                     ins.top + ins.bottom);
    m.size.x = fmaxf(c.min_width, fminf(m.size.x, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(m.size.y, c.max_height));
    m.baseline = NAN;
    return m;
}

static int32_t lnv_wtv_acquire_slot_idx_(LnvUi *ui, LnvUiTreeViewState_ *st, uint32_t view_type, uint64_t node_id,
                                         uint64_t expected_ver)
{
    uint32_t i;
    int32_t refill = -1;
    LnvNode created = {0u};
    LnvNode self_h = st->self_node;
    uint32_t saved_lay = ui->in_layout_depth;
    LnvResult r;
    ui->in_layout_depth = 0u;
    for (i = 0u; i < st->pool_count; ++i) {
        if (!st->pool[i].in_use && st->pool[i].view_type == view_type) {
            if (st->pool[i].node.id == 0u) {
                refill = (int32_t)i;
                break;
            }
            st->pool[i].in_use = true;
            st->pool[i].keep = true;
            st->pool[i].bound_valid = false;
            st->pool[i].bound_dirty = false;
            st->pool[i].bound_id = node_id;
            (void)lnv_node_set_enum(ui, st->pool[i].node, LNV_PROP_VISIBILITY, 0u);
            ui->in_layout_depth = saved_lay;
            return (int32_t)i;
        }
    }
    if (refill < 0) {
        for (i = 0u; i < st->pool_count; ++i) {
            if (!st->pool[i].in_use && st->pool[i].node.id == 0u) { refill = (int32_t)i; break; }
        }
    }
    if (!st->has_delegate || st->delegate.create_item == NULL) {
        ui->in_layout_depth = saved_lay;
        return -1;
    }
    r = st->delegate.create_item(ui, view_type, st->delegate.user, &created);
    if (r != LNV_OK || created.id == 0u) {
        lnv_uilay_failed_(ui, self_h, r);
        ui->in_layout_depth = saved_lay;
        return -1;
    }
    /* Re-validate widget liveness and structural version after create_item callback (KI-179). */
    {
        const LnvUiNode_ *sn = lnv_ui_get_node_(ui, self_h);
        if (sn == NULL || sn->widget_state == NULL) {
            if (lnv_ui_get_node_(ui, created) != NULL) (void)lnv_node_destroy(ui, created);
            ui->in_layout_depth = saved_lay;
            return -1;
        }
        st = (LnvUiTreeViewState_ *)sn->widget_state;
        if (st->struct_version != expected_ver) {
            if (lnv_ui_get_node_(ui, created) != NULL) (void)lnv_node_destroy(ui, created);
            ui->in_layout_depth = saved_lay;
            return -1;
        }
    }
    if (lnv_uitree_attach_internal_(ui, self_h, created) != LNV_OK) {
        (void)lnv_node_destroy(ui, created);
        ui->in_layout_depth = saved_lay;
        return -1;
    }
    if (refill >= 0 && (uint32_t)refill < st->pool_count && !st->pool[refill].in_use && st->pool[refill].node.id == 0u) {
        i = (uint32_t)refill;
    } else {
        if (st->pool_count == st->pool_cap) {
            uint32_t ncap = st->pool_cap == 0u ? 32u : st->pool_cap * 2u;
            LnvWtvPoolSlot_ *np = (LnvWtvPoolSlot_ *)lnv_realloc(
                ui->alloc, st->pool, (size_t)st->pool_cap * sizeof(LnvWtvPoolSlot_),
                (size_t)ncap * sizeof(LnvWtvPoolSlot_), LNV_ALIGNOF(LnvWtvPoolSlot_));
            if (np == NULL) {
                lnv_uilay_failed_(ui, self_h, LNV_ERR_OUT_OF_MEMORY);
                (void)lnv_node_destroy(ui, created);
                ui->in_layout_depth = saved_lay;
                return -1;
            }
            st->pool = np;
            st->pool_cap = ncap;
        }
        i = st->pool_count++;
    }
    memset(&st->pool[i], 0, sizeof(st->pool[i]));
    st->pool[i].view_type = view_type;
    st->pool[i].node = created;
    st->pool[i].in_use = true;
    st->pool[i].keep = true;
    st->pool[i].bound_id = node_id;
    (void)lnv_node_set_enum(ui, created, LNV_PROP_VISIBILITY, 0u);
    ui->in_layout_depth = saved_lay;
    return (int32_t)i;
}

static int32_t lnv_wtv_find_active_slot_(const LnvUiTreeViewState_ *st, uint32_t view_type, uint64_t node_id)
{
    uint32_t i;
    for (i = 0u; i < st->pool_count; ++i) {
        if (st->pool[i].in_use && st->pool[i].view_type == view_type && st->pool[i].bound_id == node_id) {
            return (int32_t)i;
        }
    }
    return -1;
}

/* What the scrollbar takes from the rows. */
static float lnv_wtv_bar_space_(const LnvUiTreeViewState_ *st)
{
    return st->sb_visible && !st->sb_overlay ? LNV_W_SCROLLBAR_THICKNESS : 0.0f;
}

static void lnv_wtv_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    float item_ext, indent;
    double scroll_y = 0.0, max_y;
    uint32_t first_row, last_row, i, p;
    uint64_t ver0;
    LnvRect rows;
    bool focused;
    if (st == NULL || n == NULL || !lnv_wtv_rows_for_layout_(self->ui, st)) return; /* the cells stay where they are */
    st->last_content = content_rect;

    if (st->row_count == 0u || st->rows == NULL || !st->has_delegate || st->delegate.create_item == NULL) {
        if (!lnv_wtv_unbind_all_pool_(self->ui, st)) return;
        n = lnv_ui_get_node_(self->ui, self->node);
        if (n != NULL) {
            lnv_wtv_mot_commit_(self->ui, st,
                                lnv_wtv_scroll_y_d_(self->ui, n) + (double)lnv_uiscroll_over_(self->ui, self->node).y);
        }
        return;
    }
    ver0 = st->struct_version;

    item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(self->ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
    indent = lnv_wtv_float_prop_(self->ui, n, LNV_PROP_INDENT, 18.0f);
    st->last_viewport_h = content_rect.h;
    scroll_y = lnv_wtv_scroll_y_d_(self->ui, n);
    max_y = lnv_wtv_max_scroll_(self->ui, n);
    if (scroll_y > max_y) { /* there is less to show than before */
        const double prev_sy = scroll_y;
        scroll_y = max_y;
        st->scroll_y_d = scroll_y;
        /* Nobody has seen it beyond the end, where the application may have put it. */
        st->mot_last_scroll += scroll_y - fmin(prev_sy, fmax(st->mot_last_scroll, scroll_y));
        (void)lnv_wtv_write_scroll_prop_(self->ui, self->node, st, lnv_vec2(0.0f, (float)scroll_y));
        n = lnv_ui_get_node_(self->ui, self->node);
        if (n == NULL || n->widget_state == NULL) return;
        st = (LnvUiTreeViewState_ *)n->widget_state;
    }
    st->sb_visible = lnv_uisb_wanted_(self->ui, n, max_y > 0.5);
    st->sb_overlay = lnv_uisb_overlay_(self->ui, n, false);
    rows = lnv_uiscroll_inside_(content_rect, lnv_uiscroll_insets_(self->ui, n));
    lnv_wtv_row_range_(scroll_y - (double)(rows.y - content_rect.y), content_rect.h, item_ext, st->row_count, &first_row, &last_row);
    scroll_y += (double)lnv_uiscroll_over_(self->ui, self->node).y;
    focused = (n->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u;
    if (st->bound_rtl != (n->layout_cache.direction == 2u)) {
        st->bound_rtl = !st->bound_rtl;
        st->needs_rebind_all = true;
    }

    /* Pass 1: mark active slots whose (view_type, node_id) stays visible, then recycle the rest first
     * so scrolled-in rows immediately reuse pooled nodes with zero allocations (KI-319). */
    for (p = 0u; p < st->pool_count; ++p) st->pool[p].keep = false;
    for (i = first_row; i < last_row; ++i) {
        LnvWtvRow_ rw = st->rows[i];
        uint32_t vt = 0u;
        int32_t sidx;
        if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->item_view_type != NULL) {
            vt = st->model->vtbl->item_view_type(st->model, rw.node_id);
            n = lnv_ui_get_node_(self->ui, self->node);
            if (n == NULL || n->widget_state == NULL) return;
            st = (LnvUiTreeViewState_ *)n->widget_state;
            if (st->struct_version != ver0 || st->rows == NULL || i >= st->row_count) {
                lnv_ui_mark_node_dirty_handle_(self->ui, self->node,
                                                LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
                return;
            }
        }
        sidx = lnv_wtv_find_active_slot_(st, vt, rw.node_id);
        if (sidx >= 0) st->pool[sidx].keep = true;
    }
    if (!lnv_wtv_unbind_slots_(self->ui, st, true)) return;
    n = lnv_ui_get_node_(self->ui, self->node);
    if (n == NULL || n->widget_state == NULL) return;
    st = (LnvUiTreeViewState_ *)n->widget_state;
    if (st->struct_version != ver0 || st->rows == NULL) {
        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
        return;
    }

    for (i = first_row; i < last_row; ++i) {
        LnvWtvRow_ rw;
        uint32_t vt = 0u;
        int32_t sidx;
        LnvNode item_node = {0u};
        bool need_bind = false;
        n = lnv_ui_get_node_(self->ui, self->node);
        if (n == NULL || n->widget_state == NULL) return;
        st = (LnvUiTreeViewState_ *)n->widget_state;
        if (st->struct_version != ver0 || st->rows == NULL || i >= st->row_count) {
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            return;
        }
        rw = st->rows[i];
        if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->item_view_type != NULL) {
            vt = st->model->vtbl->item_view_type(st->model, rw.node_id);
            n = lnv_ui_get_node_(self->ui, self->node);
            if (n == NULL || n->widget_state == NULL) return;
            st = (LnvUiTreeViewState_ *)n->widget_state;
            if (st->struct_version != ver0 || st->rows == NULL || i >= st->row_count) {
                lnv_ui_mark_node_dirty_handle_(self->ui, self->node,
                                                LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
                return;
            }
        }
        sidx = lnv_wtv_find_active_slot_(st, vt, rw.node_id);
        if (sidx < 0) {
            sidx = lnv_wtv_acquire_slot_idx_(self->ui, st, vt, rw.node_id, ver0);
            n = lnv_ui_get_node_(self->ui, self->node);
            if (n == NULL || n->widget_state == NULL) return;
            st = (LnvUiTreeViewState_ *)n->widget_state;
            if (st->struct_version != ver0 || st->rows == NULL || i >= st->row_count) {
                lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
                return;
            }
            need_bind = true;
        }
        if (sidx >= 0) {
            LnvWtvPoolSlot_ *slot = &st->pool[sidx];
            LnvUiNode_ *in;
            bool is_rtl = (n->layout_cache.direction == 2u);
            float lead_off = LNV_W_TREE_LEAD_ + (float)rw.depth * indent + LNV_W_TREE_ARROW_;
            float x_off = is_rtl ? rows.x : (rows.x + lead_off);
            float y_off = rows.y + (float)((double)i * (double)item_ext - scroll_y);
            float w = fmaxf(0.0f, rows.w - lead_off - lnv_wtv_bar_space_(st));
            uint64_t dummy = 0ull;
            bool is_sel = lnv_hashmap_u64_get(&st->selected_set, rw.node_id, &dummy);
            bool is_primary = (rw.node_id == st->primary_selected);
            uint32_t parity = i & 1u;

            item_node = slot->node;
            if (st->needs_rebind_all || !slot->bound_valid || slot->bound_dirty ||
                slot->bound_id != rw.node_id ||
                slot->bound_depth != rw.depth ||
                slot->bound_parity != parity ||
                slot->bound_expanded != rw.expanded ||
                slot->bound_has_children != rw.has_children ||
                slot->bound_selected != is_sel ||
                slot->bound_is_primary != is_primary ||
                slot->bound_focused != focused) {
                need_bind = true;
            }
            slot->bound_valid = true;
            slot->bound_dirty = false;
            slot->bound_id = rw.node_id;
            slot->bound_index = i;
            slot->bound_depth = rw.depth;
            slot->bound_parity = parity;
            slot->bound_expanded = rw.expanded;
            slot->bound_has_children = rw.has_children;
            slot->bound_selected = is_sel;
            slot->bound_is_primary = is_primary;
            slot->bound_focused = focused;

            in = lnv_ui_get_node_(self->ui, item_node);
            if (need_bind && in != NULL && st->delegate.bind_item != NULL) {
                uint32_t saved_lay = self->ui->in_layout_depth;
                self->ui->in_layout_depth = 0u;
                st->delegate.bind_item(self->ui, item_node, st->model, rw.node_id, rw.depth,
                                       rw.expanded, rw.has_children, st->delegate.user);
                self->ui->in_layout_depth = saved_lay;
                /* Re-validate widget liveness & structural version after bind_item (KI-179). */
                n = lnv_ui_get_node_(self->ui, self->node);
                if (n == NULL || n->widget_state == NULL) return;
                st = (LnvUiTreeViewState_ *)n->widget_state;
                if (st->struct_version != ver0 || st->rows == NULL || i >= st->row_count) {
                    lnv_ui_mark_node_dirty_(self->ui, (LnvUiNode_ *)(uintptr_t)n,
                                            LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
                    return;
                }
            }
            in = lnv_ui_get_node_(self->ui, item_node);
            if (in != NULL) lnv_uiev_set_managed_state_(self->ui, in, LNV_STATE_DRAGGED, lnv_uiev_row_dragged_(self->ui, self->node, i));
            (void)lnv_uistyle_reconcile_node_ext_(self->ui, item_node);
            in = lnv_ui_get_node_(self->ui, item_node);
            if (in != NULL) {
                LnvConstraints ic = {0.0f, w, 0.0f, item_ext};
                LnvMeasureResult im = lnv_uilay_measure_node_ext_(self->ui, in, ic);
                float ch = (im.size.y > 0.0f && im.size.y < item_ext) ? im.size.y : item_ext;
                float cy = y_off + floorf((item_ext - ch) * 0.5f);
                in = lnv_ui_get_node_(self->ui, item_node);
                if (in != NULL) {
                    lnv_uilay_arrange_node_ext_(self->ui, in, lnv_rect(x_off, cy, w, ch), lnv_vec2(w, item_ext));
                }
                n = lnv_ui_get_node_(self->ui, self->node);
                if (n == NULL || n->widget_state == NULL) return;
                st = (LnvUiTreeViewState_ *)n->widget_state;
                if (st->struct_version != ver0 || st->rows == NULL || i >= st->row_count) {
                    lnv_ui_mark_node_dirty_(self->ui, (LnvUiNode_ *)(uintptr_t)n,
                                            LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
                    return;
                }
            }
        }
    }
    st->needs_rebind_all = false;
    lnv_wtv_mot_commit_(self->ui, st, scroll_y);
}

static void lnv_wtv_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvColor8 bg;
    LnvPaint bp;
    if (n == NULL) return;
    bg = lnv_w_theme_color_(self->ui, n, "color.surface", lnv_color8(0xFAu, 0xFBu, 0xFCu, 0xFFu));
    bp = lnv_paint_solid(bg);
    lnv_canvas_fill_rounded_rect(canvas, bounds, lnv_w_theme_radii_(self->ui, n, "radius.sm", 5.0f), &bp);
}

static LNV_UI_NOINLINE_ float lnv_wtv_row_mot_(const LnvUi *ui, const LnvUiTreeViewState_ *st, uint64_t nid,
                                               float *io_dx, float *io_ry)
{
    uint32_t p;
    float alpha = 1.0f;
    for (p = 0u; p < st->pool_count; ++p) {
        if (st->pool[p].in_use && st->pool[p].bound_id == nid) {
            const LnvUiNode_ *in = lnv_ui_get_node_(ui, st->pool[p].node);
            if (in != NULL && in->layout.has_arranged) {
                LnvRect dr = lnv_uimotion_drawn_rect_(ui, in, &alpha);
                *io_dx = dr.x - in->layout.bounds.x;
                *io_ry += dr.y - in->layout.bounds.y;
            }
            break;
        }
    }
    return alpha;
}

typedef struct LnvWtvChrome_ {
    const LnvUi *ui;
    const LnvUiNode_ *n;
    LnvCanvas *canvas;
    const LnvPaint *gp;
    float cr_x, right, item_ext, indent, scale;
    bool is_rtl;
} LnvWtvChrome_;

static LNV_UI_NOINLINE_ void lnv_wtv_draw_chrome_(const LnvWtvChrome_ *c, float dx, float ry,
                                                  uint32_t depth, uint32_t flags, LnvColor8 ink)
{
    uint32_t d;
    /* Subtle vertical indent guides for ancestor depth levels (IDE hierarchy clarity). */
    for (d = 0u; d < depth && d < 16u; ++d) {
        float gx = (c->is_rtl ? (c->right - 12.0f - (float)d * c->indent) : (c->cr_x + 12.0f + (float)d * c->indent)) + dx;
        lnv_canvas_fill_rect(c->canvas, lnv_w_snap_vrule_(gx, ry, 1.0f, c->item_ext, c->scale), c->gp);
    }
    if ((flags & LNV_MOT_ROW_HAS_KIDS) != 0u) {
        const char *iname = (flags & LNV_MOT_ROW_EXPANDED) != 0u ? "chevron-down" : (c->is_rtl ? "chevron-left" : "chevron-right");
        float ix = (c->is_rtl ? (c->right - 6.0f - (float)depth * c->indent - 16.0f) : (c->cr_x + 8.0f + (float)depth * c->indent)) + dx;
        LnvRect ibox = lnv_rect(ix, ry + (c->item_ext - 12.0f) * 0.5f, 12.0f, 12.0f);
        lnv_ui_icon_draw_(c->ui->self_mut, c->canvas, iname, ibox, ink);
    }
}

static void lnv_wtv_draw_more_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds, bool over)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)n->widget_state;
    LnvColor8 border_c, accent_c, sel_bg, hover_bg, guide_c;
    LnvPaint sp, hp, ap, gp;
    LnvWtvChrome_ ch;
    double scroll_y = 0.0;
    uint32_t first_row, last_row, i;
    bool focused;
    if (st == NULL) return;
    if (over) {
        lnv_w_draw_border_and_focus_(ui, n, canvas, bounds, &st->last_focus_ring_mode);
        return;
    }
    border_c = lnv_w_theme_color_(ui, n, "color.border", lnv_color8(0xD8u, 0xDEu, 0xE8u, 0xFFu));
    accent_c = lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
    sel_bg = lnv_w_theme_color_(ui, n, "color.list.selected",
                                lnv_color8(accent_c.r, accent_c.g, accent_c.b, 48u));
    hover_bg = lnv_w_theme_color_(ui, n, "color.list.hover",
                                  lnv_color8(accent_c.r, accent_c.g, accent_c.b, 20u));
    guide_c = lnv_w_color_with_alpha_(border_c, 0.65f);
    focused = (n->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u;
    sp = lnv_paint_solid(sel_bg);
    hp = lnv_paint_solid(hover_bg);
    ap = lnv_paint_solid(accent_c);
    gp = lnv_paint_solid(guide_c);
    scroll_y = lnv_wtv_scroll_y_d_(ui, n);

    {
        LnvRect view = lnv_w_content_rect_(n, bounds);
        LnvRect cr = lnv_wtv_rows_rect_(ui, n, bounds);
        bool focus_visible = (n->states & LNV_STATE_FOCUS_VISIBLE) != 0u;
        bool drew_row_focus = false;
        LnvColor8 icon_col = lnv_w_color_with_alpha_(lnv_w_effective_fg_(ui, n), 0.72f);
        /* Rows that begin at the right begin beside the scrollbar. */
        float bar_w = (n->layout_cache.direction == 2u) ? lnv_wtv_bar_space_(st) : 0.0f;
        ch.ui = ui; ch.n = n; ch.canvas = canvas; ch.gp = &gp;
        ch.cr_x = cr.x; ch.right = cr.x + cr.w - bar_w;
        ch.item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
        ch.indent = lnv_wtv_float_prop_(ui, n, LNV_PROP_INDENT, 18.0f);
        ch.scale = lnv_ui_effective_content_scale_(ui, n->self_handle);
        ch.is_rtl = (n->layout_cache.direction == 2u);
        lnv_wtv_row_range_(scroll_y - (double)(cr.y - view.y), bounds.h, ch.item_ext, st->row_count, &first_row, &last_row);
        scroll_y += (double)lnv_uiscroll_over_(ui, n->self_handle).y;
        for (i = first_row; i < last_row; ++i) {
            const LnvWtvRow_ *rw = &st->rows[i];
            float ry = cr.y + (float)((double)i * (double)ch.item_ext - scroll_y), dx = 0.0f;
            float alpha = ui->motion != NULL ? lnv_wtv_row_mot_(ui, st, rw->node_id, &dx, &ry) : 1.0f;
            LnvRect rr;
            uint64_t dummy = 0ull;
            bool is_sel = lnv_hashmap_u64_get(&st->selected_set, rw->node_id, &dummy);
            LnvColor8 ink = is_sel ? accent_c : icon_col;
            if (alpha <= 0.0f) continue;
            if (alpha < 1.0f) lnv_canvas_push_opacity(canvas, alpha);
            rr = lnv_rect(cr.x + 2.0f + dx, ry + 1.0f, fmaxf(0.0f, cr.w - 4.0f - bar_w), fmaxf(0.0f, ch.item_ext - 2.0f));
            if (is_sel) {
                lnv_canvas_fill_rounded_rect(canvas, rr, lnv_corner_radii(4.0f), &sp);
                if (rw->node_id == st->primary_selected) {
                    float bar_x = ch.is_rtl ? (rr.x + rr.w - 2.5f) : rr.x;
                    lnv_canvas_fill_rounded_rect(canvas, lnv_rect(bar_x, rr.y + 3.0f, 2.5f, fmaxf(0.0f, rr.h - 6.0f)),
                                                 lnv_corner_radii(1.25f), &ap);
                    if (focused && focus_visible) {
                        lnv_w_draw_row_focus_ring_(ui, n, canvas, rr, lnv_corner_radii(4.0f));
                        drew_row_focus = true;
                    }
                }
            } else if ((int32_t)i == st->hovered_row) {
                lnv_canvas_fill_rounded_rect(canvas, rr, lnv_corner_radii(4.0f), &hp);
            }
            if (lnv_uiev_row_dragged_(ui, n->self_handle, i)) ink = lnv_w_color_with_alpha_(ink, ui->drag->source_opacity);
            lnv_wtv_draw_chrome_(&ch, dx, ry, rw->depth,
                                 (rw->has_children ? LNV_MOT_ROW_HAS_KIDS : 0u) | (rw->expanded ? LNV_MOT_ROW_EXPANDED : 0u),
                                 ink);
            if (alpha < 1.0f) lnv_canvas_pop(canvas);
        }
        if (ui->motion != NULL && (n->layout.motion_flags & LNV_UI_MOT_HAS_EXITS) != 0u) {
            size_t ecur = 0u;
            LnvUiMotRowExitInfo_ ei;
            while (ui->motion->hooks->next_row_exit(ui, n, &ecur, &ei)) {
                if (ei.opacity <= 0.0f) continue;
                if (ei.opacity < 1.0f) lnv_canvas_push_opacity(canvas, ei.opacity);
                lnv_wtv_draw_chrome_(&ch, ei.dx, ei.y - floorf((ch.item_ext - ei.h) * 0.5f),
                                     ei.depth, ei.flags, icon_col);
                if (ei.opacity < 1.0f) lnv_canvas_pop(canvas);
            }
        }
        st->last_focus_ring_mode = drew_row_focus ? 1u : 0u;
    }
}

static void lnv_wtv_scroll_bars_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollBars_ *out)
{
    const LnvUiTreeViewState_ *st = (const LnvUiTreeViewState_ *)n->widget_state;
    LnvRect cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    if (cr.w > 2.0f && cr.h > 2.0f) cr = lnv_rect(cr.x + 1.0f, cr.y + 1.0f, cr.w - 2.0f, cr.h - 2.0f); /* the border */
    out->area[1] = lnv_uiscroll_inside_(cr, lnv_uiscroll_insets_(ui, n));
    out->view[1] = (double)out->area[1].h;
    out->shown[1] = st->sb_visible;
    out->overlay = st->sb_overlay;
    out->outline = lnv_w_theme_radii_(ui, n, "radius.sm", 5.0f);
}

uint8_t lnv_wtv_last_focus_ring_mode_for_test_(const LnvUi *ui, LnvNode node)
{
    LnvUiTreeViewState_ *st = NULL;
    if (lnv_wtv_resolve_(ui, node, &st, NULL) != LNV_OK || st == NULL) return 0u;
    return st->last_focus_ring_mode;
}

void lnv_wtv_set_max_rows_for_test_(LnvUi *ui, LnvNode node, uint32_t max_rows)
{
    LnvUiTreeViewState_ *st = NULL;
    if (lnv_wtv_resolve_(ui, node, &st, NULL) == LNV_OK && st != NULL) st->max_rows = max_rows;
}

static void lnv_wtv_focus_only_(LnvUi *ui, LnvNode node, LnvUiTreeViewState_ *st, uint64_t nid)
{
    st->primary_selected = nid;
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
}

static bool lnv_wtv_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL || (n->states & LNV_STATE_DISABLED) != 0u || event == NULL) return false;
    if (!lnv_wtv_rows_are_there_(self->ui, st)) return false;

    if (event->type == LNV_UI_EVENT_POINTER_WHEEL && event->input != NULL && st->row_count > 0u) {
        LnvVec2 wheel = lnv_uiev_wheel_delta_(event->input, lnv_uiscroll_wheel_view_(self->ui, n));
        if (!lnv_uiscroll_add_(self->ui, self->node, lnv_vec2(0.0f, wheel.y), event->input)) return false;
        event->handled = true;
        return true;
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && st->row_count > 0u) {
        LnvRect local_b = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
        LnvRect cr = lnv_w_content_rect_(n, local_b);
        LnvRect rows = lnv_wtv_rows_rect_(self->ui, n, local_b);
        float item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(self->ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
        double scroll_y = lnv_wtv_scroll_y_d_(self->ui, n);
        int32_t next_hover = -1;
        if (isfinite(event->position.x) && isfinite(event->position.y) &&
            event->position.x >= rows.x && event->position.x < rows.x + rows.w &&
            event->position.y >= cr.y && event->position.y < cr.y + cr.h) {
            double raw = floor(((double)(event->position.y - rows.y) + scroll_y) / (double)item_ext);
            if (isfinite(raw) && raw >= 0.0 && raw < (double)st->row_count) next_hover = (int32_t)raw;
        }
        if (next_hover != st->hovered_row) {
            st->hovered_row = next_hover;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_LEAVE) {
        if (st->hovered_row != -1) {
            st->hovered_row = -1;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (st->single_on_release && event->input != NULL &&
        (event->type == LNV_UI_EVENT_POINTER_CANCEL ||
         (event->type == LNV_UI_EVENT_POINTER_UP && (event->input->u.pointer.button == LNV_BUTTON_LEFT ||
                                                     event->input->u.pointer.button == LNV_BUTTON_NONE)))) {
        st->single_on_release = false; /* a drag cancels the press, and leaves the nodes selected */
        if (event->type == LNV_UI_EVENT_POINTER_UP && lnv_wtv_find_visible_(st, st->primary_selected) >= 0 &&
            lnv_wtv_selection_mode_(self->ui, n) == 2u) {
            (void)lnv_tree_view_select_node(self->ui, self->node, st->primary_selected, true);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT && st->row_count > 0u) {
        LnvRect local_b = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
        LnvRect cr = lnv_w_content_rect_(n, local_b);
        LnvRect rows = lnv_wtv_rows_rect_(self->ui, n, local_b);
        float item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(self->ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
        float indent = lnv_wtv_float_prop_(self->ui, n, LNV_PROP_INDENT, 18.0f);
        double scroll_y = lnv_wtv_scroll_y_d_(self->ui, n);
        double raw_row;
        uint32_t row_idx;
        st->single_on_release = false;
        if (!isfinite(event->position.x) || !isfinite(event->position.y)) return false;
        if (event->position.x < rows.x || event->position.x >= rows.x + rows.w ||
            event->position.y < cr.y || event->position.y >= cr.y + cr.h) {
            return false;
        }
        raw_row = floor(((double)(event->position.y - rows.y) + scroll_y) / (double)item_ext);
        if (!isfinite(raw_row) || raw_row < 0.0 || raw_row >= (double)st->row_count) {
            return false;
        }
        row_idx = (uint32_t)raw_row;
        {
            /* Snapshot value-only intent BEFORE any callback (focus / SELECTION_CHANGE)
             * that may mutate/replace/unbind+free the model, reallocate rows, or destroy
             * the node (KI-172). Compare ONLY the numeric model_gen (never a raw model
             * pointer that the callback may have freed). */
            const LnvWtvRow_ *rw = &st->rows[row_idx];
            uint64_t target_id = rw->node_id;
            uint64_t orig_model_gen = st->model_gen;
            bool is_rtl = (n->layout_cache.direction == 2u);
            float ptx = event->position.x;
            float gx0 = is_rtl ? (rows.x + rows.w - lnv_wtv_bar_space_(st) - LNV_W_TREE_LEAD_ - (float)rw->depth * indent - LNV_W_TREE_ARROW_)
                               : (rows.x + LNV_W_TREE_LEAD_ + (float)rw->depth * indent);
            /* 48 DIP for a finger (RFC-0025 §8.1), but only in its own row. */
            float reach = event->input->u.pointer.pointer_type == LNV_POINTER_TOUCH ? 14.0f : 0.0f;
            bool want_toggle = rw->has_children && (ptx >= gx0 - reach && ptx < gx0 + LNV_W_TREE_ARROW_ + reach);
            bool was_expanded = rw->expanded;
            bool shift = (event->input->u.pointer.mods & LNV_MOD_SHIFT) != 0u;
            bool ctrl = (event->input->u.pointer.mods & (LNV_MOD_CTRL | LNV_MOD_SUPER)) != 0u;
            uint32_t sel_mode = lnv_wtv_selection_mode_(self->ui, n);
            LnvResult sel_r = LNV_OK;
            LnvUiTreeViewState_ *st_cur = NULL;
            const LnvUiNode_ *n_cur = NULL;
            int32_t pos;

            (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
            if (lnv_wtv_resolve_(self->ui, self->node, &st_cur, &n_cur) != LNV_OK ||
                (n_cur->states & LNV_STATE_DISABLED) != 0u ||
                st_cur->model == NULL || st_cur->model_gen != orig_model_gen) {
                return true;
            }
            pos = lnv_wtv_find_visible_(st_cur, target_id);
            if (pos < 0) return true;
            (void)lnv_uiev_can_reorder_(self->ui, n_cur); /* tells the application if it has forgotten something */
            if (sel_mode == 2u && !shift && !ctrl && !want_toggle && event->input->u.pointer.pointer_type != LNV_POINTER_TOUCH &&
                lnv_hashmap_u64_count(&st_cur->selected_set) > 1u && lnv_wtv_press_selected_(self->ui, self->node, st_cur, target_id)) {
                return true;
            }

            if (sel_mode == 0u) {
                lnv_wtv_focus_only_(self->ui, self->node, st_cur, target_id);
            } else if (sel_mode == 2u && shift && st_cur->anchor_node_id != 0ull) {
                int32_t anc_pos = lnv_wtv_find_visible_(st_cur, st_cur->anchor_node_id);
                if (anc_pos >= 0) {
                    sel_r = lnv_wtv_select_range_(self->ui, self->node, st_cur, (uint32_t)anc_pos, (uint32_t)pos, target_id);
                } else {
                    sel_r = lnv_tree_view_select_node(self->ui, self->node, target_id, true);
                }
            } else if (sel_mode == 2u && ctrl) {
                sel_r = lnv_wtv_toggle_selected_(self->ui, self->node, st_cur, target_id);
            } else {
                sel_r = lnv_tree_view_select_node(self->ui, self->node, target_id, true);
            }
            if (sel_r != LNV_OK || !want_toggle || shift || ctrl) return true;

            if (lnv_wtv_resolve_(self->ui, self->node, &st_cur, &n_cur) != LNV_OK ||
                (n_cur->states & LNV_STATE_DISABLED) != 0u ||
                st_cur->model == NULL || st_cur->model_gen != orig_model_gen) {
                return true;
            }
            pos = lnv_wtv_find_visible_(st_cur, target_id);
            if (pos >= 0 && (uint32_t)pos < st_cur->row_count && st_cur->rows[pos].has_children) {
                if (was_expanded && st_cur->rows[pos].expanded) {
                    (void)lnv_tree_view_collapse(self->ui, self->node, target_id);
                } else if (!was_expanded && !st_cur->rows[pos].expanded) {
                    (void)lnv_tree_view_expand(self->ui, self->node, target_id);
                }
            }
            return true;
        }
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL && st->row_count > 0u) {
        LnvKey k = event->input->u.key.key;
        LnvKeyMods mods = event->input->u.key.mods;
        bool shift = (mods & LNV_MOD_SHIFT) != 0u;
        bool ctrl = (mods & (LNV_MOD_CTRL | LNV_MOD_SUPER)) != 0u;
        uint32_t sel_mode = lnv_wtv_selection_mode_(self->ui, n);
        int32_t idx = (st->primary_selected != 0ull) ? lnv_wtv_find_visible_(st, st->primary_selected) : -1;
        bool has_cur = (idx >= 0);
        int32_t target_idx = has_cur ? idx : 0;
        bool moved = false;
        if (!has_cur) idx = 0;

        if (lnv_uiev_reorder_key_(self->ui, n, &event->input->u.key)) return true;
        if (k == LNV_KEY_DOWN) {
            target_idx = !has_cur ? 0 : (((uint32_t)idx + 1u < st->row_count) ? (idx + 1) : idx);
            moved = true;
        } else if (k == LNV_KEY_UP) {
            target_idx = !has_cur ? 0 : ((idx > 0) ? (idx - 1) : 0);
            moved = true;
        } else if (k == LNV_KEY_HOME) {
            target_idx = 0;
            moved = true;
        } else if (k == LNV_KEY_END) {
            target_idx = (int32_t)(st->row_count - 1u);
            moved = true;
        } else if (k == LNV_KEY_PAGEDOWN || k == LNV_KEY_PAGEUP) {
            float item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(self->ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
            uint32_t page = (uint32_t)fmax(1.0, floor((double)lnv_wtv_avail_h_(self->ui, n) / (double)item_ext));
            if (k == LNV_KEY_PAGEDOWN) {
                uint32_t nidx = has_cur ? ((uint32_t)idx + page) : (page > 0u ? (page - 1u) : 0u);
                target_idx = (nidx < st->row_count) ? (int32_t)nidx : (int32_t)(st->row_count - 1u);
            } else {
                target_idx = (has_cur && (uint32_t)idx > page) ? (int32_t)((uint32_t)idx - page) : 0;
            }
            moved = true;
        }

        if (moved) {
            uint64_t tid = st->rows[target_idx].node_id;
            if (sel_mode == 0u || (sel_mode == 2u && ctrl)) {
                lnv_wtv_focus_only_(self->ui, self->node, st, tid);
            } else if (sel_mode == 2u && shift && st->anchor_node_id != 0ull) {
                int32_t anc_idx = lnv_wtv_find_visible_(st, st->anchor_node_id);
                if (anc_idx >= 0) {
                    (void)lnv_wtv_select_range_(self->ui, self->node, st, (uint32_t)anc_idx, (uint32_t)target_idx, tid);
                } else {
                    (void)lnv_tree_view_select_node(self->ui, self->node, tid, true);
                }
            } else {
                (void)lnv_tree_view_select_node(self->ui, self->node, tid, true);
            }
            if (lnv_wtv_resolve_(self->ui, self->node, &st, &n) == LNV_OK) {
                lnv_wtv_ensure_row_visible_(self->ui, self->node, st, n, (uint32_t)target_idx);
            }
            return true;
        }
        if (k == LNV_KEY_SPACE && sel_mode == 2u) {
            if (ctrl) (void)lnv_wtv_toggle_selected_(self->ui, self->node, st, st->rows[idx].node_id);
            else (void)lnv_tree_view_select_node(self->ui, self->node, st->rows[idx].node_id, true);
            return true;
        }
        if (k == LNV_KEY_RIGHT || k == LNV_KEY_LEFT) {
            bool is_rtl = (n->layout_cache.direction == 2u);
            bool open_key = is_rtl ? (k == LNV_KEY_LEFT) : (k == LNV_KEY_RIGHT);
            if (open_key) {
                if (st->rows[idx].has_children) {
                    if (!st->rows[idx].expanded) {
                        (void)lnv_tree_view_expand(self->ui, self->node, st->rows[idx].node_id);
                    } else if ((uint32_t)idx + 1u < st->row_count && st->rows[idx + 1].depth > st->rows[idx].depth) {
                        uint64_t cid = st->rows[idx + 1].node_id;
                        if (sel_mode == 0u) lnv_wtv_focus_only_(self->ui, self->node, st, cid);
                        else (void)lnv_tree_view_select_node(self->ui, self->node, cid, true);
                        if (lnv_wtv_resolve_(self->ui, self->node, &st, &n) == LNV_OK) {
                            lnv_wtv_ensure_row_visible_(self->ui, self->node, st, n, (uint32_t)(idx + 1));
                        }
                    }
                    return true;
                }
            } else {
                if (st->rows[idx].expanded) {
                    (void)lnv_tree_view_collapse(self->ui, self->node, st->rows[idx].node_id);
                } else if (st->rows[idx].depth > 0u) {
                    int32_t p = idx - 1;
                    while (p >= 0 && st->rows[p].depth >= st->rows[idx].depth) --p;
                    if (p >= 0) {
                        uint64_t pid = st->rows[p].node_id;
                        if (sel_mode == 0u) lnv_wtv_focus_only_(self->ui, self->node, st, pid);
                        else (void)lnv_tree_view_select_node(self->ui, self->node, pid, true);
                        if (lnv_wtv_resolve_(self->ui, self->node, &st, &n) == LNV_OK) {
                            lnv_wtv_ensure_row_visible_(self->ui, self->node, st, n, (uint32_t)p);
                        }
                    }
                }
                return true;
            }
        }
        if (k == LNV_KEY_RETURN) {
            LnvListItemEventArgs args;
            args.index = (uint32_t)idx;
            args.key = st->rows[idx].node_id;
            (void)lnv_uiev_dispatch_ext_(self->ui, self->node, LNV_UI_EVENT_ITEM_ACTIVATE, LNV_ROUTING_BUBBLE, &args);
            return true;
        }
    }
    return false;
}

static void lnv_wtv_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LNV_UNUSED(self);
    out->role = LNV_ROLE_TREE;
}

static const char *lnv_wtv_slot_text_(const LnvUi *ui, const LnvUiTreeViewState_ *st, uint64_t node_id)
{
    uint32_t i;
    const LnvUiPropEntry_ *pt = lnv_uireg_prop_by_id_(ui, LNV_PROP_TEXT);
    if (pt == NULL) return NULL;
    for (i = 0u; i < st->pool_count; ++i) {
        if (st->pool[i].in_use && st->pool[i].bound_id == node_id) {
            const LnvUiNode_ *in = lnv_ui_get_node_(ui, st->pool[i].node);
            LnvValue v;
            if (in != NULL && lnv_uiprop_is_applicable_(ui, in, pt)) {
                (void)lnv_uiprop_eval_(ui, in, pt, &v);
                if (v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL) return v.u.str.ptr;
            }
            break;
        }
    }
    return NULL;
}

static uint32_t lnv_wtv_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    float item_ext, vp_h;
    double scroll_y;
    uint32_t first_row = 0u, last_row = 0u, count, i, emit;
    if (st == NULL || n == NULL) return 0u;
    if (!lnv_wtv_rows_are_there_(self->ui, st) || st->row_count == 0u) return 0u;
    item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(self->ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
    scroll_y = lnv_wtv_scroll_y_d_(self->ui, n) - (double)lnv_uiscroll_insets_(self->ui, n).top;
    vp_h = (st->last_viewport_h > 0.0f) ? st->last_viewport_h : n->layout.bounds.h;
    if (vp_h <= 0.0f) vp_h = 400.0f;
    lnv_wtv_row_range_(scroll_y, vp_h, item_ext, st->row_count, &first_row, &last_row);
    count = (last_row > first_row) ? (last_row - first_row) : 0u;
    emit = (count < max) ? count : max;
    if (out_sub_ids != NULL) {
        for (i = 0u; i < emit; ++i) {
            out_sub_ids[i] = first_row + i + 1u;
        }
    }
    return count;
}

static LnvResult lnv_wtv_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t sel_mode;
    if (st == NULL || n == NULL || io_info == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wtv_rows_are_there_(self->ui, st) && sub_id != 0u) return LNV_ERR_OUT_OF_MEMORY;
    sel_mode = lnv_wtv_selection_mode_(self->ui, n);
    if (sub_id == 0u) {
        float item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(self->ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
        float vp_h = (st->last_viewport_h > 0.0f) ? st->last_viewport_h : n->layout.bounds.h;
        double total_h = (double)st->row_count * (double)item_ext;
        double max_y = lnv_wtv_max_scroll_(self->ui, n);
        io_info->set_size = st->row_count;
        if (sel_mode == 2u) io_info->flags |= LNV_SEM_FLAG_MULTISELECT;
        io_info->scroll_h_percent = -1.0f;
        io_info->scroll_h_view_percent = 100.0f;
        if (max_y > 0.0 && vp_h > 0.0f) {
            double pct = (lnv_wtv_scroll_y_d_(self->ui, n) / max_y) * 100.0;
            double vp_p = ((double)lnv_wtv_avail_h_(self->ui, n) / total_h) * 100.0;
            if (pct < 0.0) pct = 0.0;
            if (pct > 100.0) pct = 100.0;
            if (vp_p < 0.0) vp_p = 0.0;
            if (vp_p > 100.0) vp_p = 100.0;
            io_info->scroll_v_percent = (float)pct;
            io_info->scroll_v_view_percent = (float)vp_p;
            io_info->base.actions |= LNV_SEM_ACTION_SCROLL;
        } else {
            io_info->scroll_v_percent = -1.0f;
            io_info->scroll_v_view_percent = 100.0f;
        }
        return LNV_OK;
    }
    {
        uint32_t idx = sub_id - 1u;
        const LnvWtvRow_ *rw;
        uint64_t dummy = 0ull;
        bool is_sel;
        if (idx >= st->row_count || st->rows == NULL) return LNV_ERR_NOT_FOUND;
        rw = &st->rows[idx];
        is_sel = lnv_hashmap_u64_get(&st->selected_set, rw->node_id, &dummy);
        io_info->base.role = LNV_ROLE_TREE_ITEM;
        io_info->base.name = lnv_wtv_slot_text_(self->ui, st, rw->node_id);
        io_info->level = rw->depth + 1u;
        io_info->set_size = rw->set_size;
        io_info->pos_in_set = rw->pos_in_set;
        io_info->base.states |= LNV_SEM_STATE_FOCUSABLE;
        if (rw->expanded) io_info->base.states |= LNV_SEM_STATE_EXPANDED;
        if (is_sel) io_info->base.states |= LNV_SEM_STATE_SELECTED;
        if (rw->node_id == st->primary_selected && (n->states & LNV_STATE_FOCUSED) != 0u) {
            io_info->base.states |= LNV_SEM_STATE_FOCUSED;
        }
        io_info->base.actions = LNV_SEM_ACTION_SCROLL_INTO_VIEW;
        if (sel_mode != 0u) {
            io_info->base.actions |= LNV_SEM_ACTION_SELECT | LNV_SEM_ACTION_CLICK;
            if (sel_mode == 2u) io_info->base.actions |= LNV_SEM_ACTION_DESELECT;
        }
        if (rw->has_children) {
            io_info->base.actions |= rw->expanded ? LNV_SEM_ACTION_COLLAPSE : LNV_SEM_ACTION_EXPAND;
        }
        if (lnv_uiev_can_reorder_(self->ui, n)) io_info->base.actions |= LNV_SEM_ACTION_MOVE_BACKWARD | LNV_SEM_ACTION_MOVE_FORWARD;
        if (n->layout.has_arranged) {
            LnvRect wb = lnv_node_window_bounds(self->ui, self->node);
            LnvRect cr = lnv_wtv_rows_rect_(self->ui, n, wb);
            float item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(self->ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
            double scroll_y = lnv_wtv_scroll_y_d_(self->ui, n);
            io_info->bounds_dip = lnv_rect(cr.x, cr.y + (float)((double)idx * (double)item_ext - scroll_y), cr.w, item_ext);
        }
    }
    return LNV_OK;
}

static LnvResult lnv_wtv_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t idx;
    uint64_t nid;
    LNV_UNUSED(arg);
    if (st == NULL || n == NULL) return LNV_ERR_STALE_HANDLE;
    if ((n->states & LNV_STATE_DISABLED) != 0u) return LNV_ERR_PRECONDITION;
    if (!lnv_wtv_rows_are_there_(self->ui, st)) return LNV_ERR_OUT_OF_MEMORY;
    if (sub_id == 0u) {
        if (action == LNV_SEM_ACTION_SCROLL) {
            double req_pct;
            if (arg == NULL || arg->type != LNV_VALUE_POINT || !isfinite(arg->u.vec2.y)) {
                return LNV_ERR_INVALID_ARGUMENT;
            }
            if (arg->u.vec2.y < 0.0f) return LNV_OK;
            req_pct = (double)arg->u.vec2.y;
            if (req_pct > 100.0) req_pct = 100.0;
            lnv_wtv_set_scroll_y_(self->ui, self->node, n, (req_pct * 0.01) * lnv_wtv_max_scroll_(self->ui, n));
            return LNV_OK;
        }
        return LNV_ERR_UNSUPPORTED;
    }
    idx = sub_id - 1u;
    if (idx >= st->row_count || st->rows == NULL) return LNV_ERR_NOT_FOUND;
    nid = st->rows[idx].node_id;
    if (action == LNV_SEM_ACTION_MOVE_BACKWARD || action == LNV_SEM_ACTION_MOVE_FORWARD) {
        return lnv_uiev_reorder_action_(self->ui, n, (uint32_t)idx, action);
    }
    if (action == LNV_SEM_ACTION_SCROLL_INTO_VIEW) {
        lnv_wtv_ensure_row_visible_(self->ui, self->node, st, n, idx);
        return lnv_ui_get_node_(self->ui, self->node) != NULL ? LNV_OK : LNV_ERR_STALE_HANDLE;
    }
    if (action == LNV_SEM_ACTION_SELECT || action == LNV_SEM_ACTION_CLICK) {
        uint32_t sel_mode = lnv_wtv_selection_mode_(self->ui, n);
        if (sel_mode == 0u) {
            if (action == LNV_SEM_ACTION_SELECT) return LNV_ERR_PRECONDITION;
            lnv_wtv_focus_only_(self->ui, self->node, st, nid);
            return LNV_OK;
        }
        return lnv_tree_view_select_node(self->ui, self->node, nid, sel_mode != 2u);
    }
    if (action == LNV_SEM_ACTION_DESELECT) {
        uint64_t dummy = 0ull;
        if (lnv_wtv_selection_mode_(self->ui, n) != 2u) return LNV_ERR_UNSUPPORTED;
        if (lnv_hashmap_u64_remove(&st->selected_set, nid, &dummy)) {
            if (st->primary_selected == nid) st->primary_selected = 0ull;
            lnv_wtv_emit_selection_change_(self->ui, self->node, st);
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node,
                                           LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
        }
        return lnv_ui_get_node_(self->ui, self->node) != NULL ? LNV_OK : LNV_ERR_STALE_HANDLE;
    }
    if (action == LNV_SEM_ACTION_EXPAND) {
        return lnv_tree_view_expand(self->ui, self->node, nid);
    }
    if (action == LNV_SEM_ACTION_COLLAPSE) {
        return lnv_tree_view_collapse(self->ui, self->node, nid);
    }
    return LNV_ERR_UNSUPPORTED;
}

static uint32_t lnv_wtv_sem_focused_sub_(const LnvWidgetSelf *self)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    int32_t idx;
    if (st == NULL || n == NULL || (n->states & LNV_STATE_FOCUSED) == 0u || st->primary_selected == 0ull) {
        return 0u;
    }
    if (!lnv_wtv_rows_are_there_(self->ui, st)) return 0u;
    idx = lnv_wtv_find_visible_(st, st->primary_selected);
    return (idx >= 0) ? ((uint32_t)idx + 1u) : 0u;
}

static uint32_t lnv_wtv_sem_hit_test_sub_(const LnvWidgetSelf *self, LnvVec2 local_point)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect cr, rows, box;
    float item_ext;
    double scroll_y, raw;
    if (st == NULL || n == NULL) return 0u;
    if (!isfinite(local_point.x) || !isfinite(local_point.y)) return 0u;
    if (!lnv_wtv_rows_are_there_(self->ui, st) || st->row_count == 0u) return 0u;
    box = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
    cr = lnv_w_content_rect_(n, box);
    rows = lnv_wtv_rows_rect_(self->ui, n, box);
    if (local_point.x < rows.x || local_point.x >= rows.x + rows.w ||
        local_point.y < cr.y || local_point.y >= cr.y + cr.h) {
        return 0u;
    }
    item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(self->ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
    scroll_y = lnv_wtv_scroll_y_d_(self->ui, n);
    raw = floor(((double)(local_point.y - rows.y) + scroll_y) / (double)item_ext);
    if (!isfinite(raw) || raw < 0.0 || raw >= (double)st->row_count) return 0u;
    return (uint32_t)raw + 1u;
}

/* ==== Rows for ui_reorder.c ================================================================== */

static void lnv_wtv_drag_info_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiRows_ *out)
{
    const LnvUiTreeViewState_ *st = (const LnvUiTreeViewState_ *)n->widget_state;
    LnvRect box = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
    LnvRect view = lnv_w_content_rect_(n, box), rows = lnv_wtv_rows_rect_(ui, n, box);
    /* Only a command asks for it, and there is none while a drag runs: do not search for it in each frame of that. */
    int32_t focused = st->primary_selected != 0ull && ui->drag->rows_of.id == 0u ? lnv_wtv_find_visible_(st, st->primary_selected) : -1;
    out->tree = st->model;
    out->nodes = st->rows;
    out->count = st->row_count;
    out->ahead = st->tree_dirty;
    out->across = 1u;
    out->mode = lnv_wtv_selection_mode_(ui, n);
    out->focused = focused >= 0 ? (uint32_t)focused : LNV_LIST_NO_INDEX;
    out->area = lnv_rect(rows.x, view.y, fmaxf(0.0f, rows.w - lnv_wtv_bar_space_(st)), view.h);
    out->indent = lnv_wtv_float_prop_(ui, n, LNV_PROP_INDENT, 18.0f);
}

static LnvResult lnv_wtv_drag_selected_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec *out)
{
    const LnvUiTreeViewState_ *st = (const LnvUiTreeViewState_ *)n->widget_state;
    LnvUiListRange_ one;
    LnvResult r = LNV_OK;
    uint64_t dummy = 0ull;
    uint32_t i;
    (void)ui;
    for (i = 0u; r == LNV_OK && i < st->row_count; ++i) {
        one.start = one.end = i;
        if (lnv_hashmap_u64_get(&st->selected_set, st->rows[i].node_id, &dummy)) r = lnv_vec_push(out, &one);
    }
    return r;
}

static bool lnv_wtv_drag_is_selected_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row)
{
    const LnvUiTreeViewState_ *st = (const LnvUiTreeViewState_ *)n->widget_state;
    uint64_t dummy = 0ull;
    (void)ui;
    return row < st->row_count && lnv_hashmap_u64_get(&st->selected_set, st->rows[row].node_id, &dummy);
}

static LnvRect lnv_wtv_drag_rect_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row)
{
    const LnvUiTreeViewState_ *st = (const LnvUiTreeViewState_ *)n->widget_state;
    LnvRect rows = lnv_wtv_rows_rect_(ui, n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    float item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
    return lnv_rect(rows.x, rows.y + (float)((double)row * (double)item_ext - lnv_wtv_scroll_y_d_(ui, n)),
                    fmaxf(0.0f, rows.w - lnv_wtv_bar_space_(st)), item_ext);
}

static uint32_t lnv_wtv_drag_at_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 point)
{
    const LnvUiTreeViewState_ *st = (const LnvUiTreeViewState_ *)n->widget_state;
    LnvRect rows = lnv_wtv_rows_rect_(ui, n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    float item_ext = fmaxf(8.0f, lnv_wtv_float_prop_(ui, n, LNV_PROP_ITEM_EXTENT, 28.0f));
    double raw = floor(((double)(point.y - rows.y) + lnv_wtv_scroll_y_d_(ui, n)) / (double)item_ext);
    if (raw < 0.0) raw = 0.0;
    return raw < (double)st->row_count ? (uint32_t)raw : st->row_count;
}

static uint32_t lnv_wtv_drag_of_node_(const LnvUi *ui, const LnvUiNode_ *n, LnvNode node)
{
    const LnvUiTreeViewState_ *st = (const LnvUiTreeViewState_ *)n->widget_state;
    const LnvUiNode_ *c;
    uint32_t guard = 0u, i;
    while ((c = lnv_ui_get_node_(ui, node)) != NULL && c->parent.id != n->self_handle.id && guard++ <= LNV_UI_MAX_DEPTH) {
        node = c->parent;
    }
    for (i = 0u; i < st->pool_count; ++i) {
        if (st->pool[i].in_use && st->pool[i].node.id == node.id) return (uint32_t)lnv_wtv_find_visible_(st, st->pool[i].bound_id);
    }
    return LNV_LIST_NO_INDEX;
}

static void lnv_wtv_drag_show_(LnvUi *ui, LnvNode tree_view, uint32_t row)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, tree_view);
    if (n != NULL) lnv_wtv_ensure_row_visible_(ui, tree_view, (LnvUiTreeViewState_ *)n->widget_state, n, row);
}

static LnvResult lnv_wtv_drag_make_(LnvUi *ui, LnvNode tree_view, uint32_t row, float width, LnvVec *out, LnvVec2 *out_size)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, tree_view);
    LnvUiTreeViewState_ *st = n != NULL ? (LnvUiTreeViewState_ *)n->widget_state : NULL;
    LnvUiRowPart_ part;
    LnvWtvRow_ rw;
    uint64_t ver;
    uint32_t view_type = 0u;
    LnvResult r;
    if (st == NULL || !st->has_delegate || st->delegate.create_item == NULL || row >= st->row_count) return LNV_ERR_PRECONDITION;
    rw = st->rows[row];
    ver = st->struct_version;
    memset(&part, 0, sizeof(part));
    part.rect = lnv_wtv_drag_rect_(ui, n, row);
    part.rect.x = part.rect.y = 0.0f;
    part.rect.w -= LNV_W_TREE_LEAD_ + (float)rw.depth * lnv_wtv_float_prop_(ui, n, LNV_PROP_INDENT, 18.0f) + LNV_W_TREE_ARROW_;
    part.rect.w = fmaxf(0.0f, fminf(part.rect.w, width));
    part.centred = true;
    part.tag = rw.node_id;
    *out_size = lnv_vec2(part.rect.w, part.rect.h);
    if (st->model->vtbl->item_view_type != NULL) view_type = st->model->vtbl->item_view_type(st->model, rw.node_id);
    r = lnv_vec_reserve(out, out->count + 1u);
    n = lnv_ui_get_node_(ui, tree_view);
    if (r != LNV_OK || n == NULL || st->struct_version != ver) return r != LNV_OK ? r : LNV_ERR_PRECONDITION; /* the next update tries again */
    r = st->delegate.create_item(ui, view_type, st->delegate.user, &part.node);
    if (r != LNV_OK || part.node.id == 0u) return r;
    if (lnv_ui_get_node_(ui, tree_view) == NULL || st->struct_version != ver) {
        (void)lnv_node_destroy(ui, part.node); /* another delegate, which there can be now, must not get it back */
        return LNV_ERR_PRECONDITION;
    }
    (void)lnv_vec_push(out, &part);
    if (st->delegate.bind_item != NULL) {
        st->delegate.bind_item(ui, part.node, st->model, rw.node_id, rw.depth, rw.expanded, rw.has_children, st->delegate.user);
    }
    return LNV_OK;
}

static void lnv_wtv_drag_unmake_(LnvUi *ui, LnvNode tree_view, const LnvUiRowPart_ *part)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, tree_view);
    const LnvUiTreeViewState_ *st = n != NULL ? (const LnvUiTreeViewState_ *)n->widget_state : NULL;
    if (st != NULL && st->has_delegate && st->delegate.unbind_item != NULL) {
        st->delegate.unbind_item(ui, part->node, part->tag, st->delegate.user);
    }
    (void)lnv_node_destroy(ui, part->node);
}

/* The arrow that opens and closes a node. */
static bool lnv_wtv_drag_button_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row, LnvVec2 point)
{
    const LnvUiTreeViewState_ *st = (const LnvUiTreeViewState_ *)n->widget_state;
    LnvRect r = lnv_wtv_drag_rect_(ui, n, row);
    float x = n->layout_cache.direction == 2u ? r.x + r.w - point.x : point.x - r.x;
    x -= LNV_W_TREE_LEAD_ + (float)st->rows[row].depth * lnv_wtv_float_prop_(ui, n, LNV_PROP_INDENT, 18.0f);
    return st->rows[row].has_children && x >= 0.0f && x < LNV_W_TREE_ARROW_;
}

static void lnv_wtv_drag_read_(LnvUi *ui, LnvNode tree_view, bool again)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, tree_view);
    LnvUiTreeViewState_ *st = n != NULL ? (LnvUiTreeViewState_ *)n->widget_state : NULL;
    if (st == NULL || lnv_ui_begin_call_(ui) != LNV_OK) return;
    if (again) st->tree_dirty = true;
    (void)lnv_wtv_rows_are_there_(ui, st);
    ui->callback_depth--; /* the caller has nodes in hand: what is destroyed goes later */
}

static uint64_t lnv_wtv_drag_closed_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 point)
{
    const LnvUiTreeViewState_ *st = (const LnvUiTreeViewState_ *)n->widget_state;
    uint32_t row = lnv_wtv_drag_at_(ui, n, point);
    if (row >= st->row_count || !st->rows[row].has_children || st->rows[row].expanded ||
        lnv_uiev_row_dragged_(ui, n->self_handle, row)) {
        return 0u;
    }
    return st->rows[row].node_id;
}

static void lnv_wtv_drag_open_(LnvUi *ui, LnvNode tree_view, uint64_t what)
{
    if (what != LNV_TREE_ROOT_ID) (void)lnv_tree_view_expand(ui, tree_view, what);
}

const LnvUiRowsHooks_ lnv_uidrag_rows_tree_view_ = {
    lnv_wtv_drag_info_, lnv_wtv_drag_selected_, lnv_wtv_drag_is_selected_, lnv_wtv_drag_at_,     lnv_wtv_drag_of_node_,
    lnv_wtv_drag_rect_, lnv_wtv_drag_show_,     lnv_wtv_drag_make_,        lnv_wtv_drag_unmake_,
    lnv_wtv_drag_button_, lnv_wtv_drag_read_,   lnv_wtv_drag_closed_,      lnv_wtv_drag_open_,
    NULL, NULL
};

/* ==== Public C API (ui_pro.h) ================================================================ */

static LnvResult lnv_wtv_set_model_(LnvUi *ui, LnvNode tree_view, LnvTreeModel *model)
{
    LnvUiTreeViewState_ *st = NULL;
    LnvTreeModel *old;
    uint64_t new_tok = 0ull, old_tok;
    LnvResult r = lnv_wtv_resolve_mutable_(ui, tree_view, "lnv_tree_view_set_model", &st, NULL);
    if (r != LNV_OK) return r;
    if (st->pool_lock_depth > 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_tree_view_set_model: called while rows are being unbound or destroyed");
    }
    if (model != NULL && (model->vtbl == NULL || model->vtbl->size < sizeof(LnvTreeModelVtbl) ||
                          model->vtbl->child_count == NULL || model->vtbl->child_id == NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    /* Subscribe to new model FIRST so subscribe failure preserves old model & state (33#26, 39#12). The old one hears of
     * it last: the application can set a model in each of these calls, and the tree then has one or the other, never both. */
    if (model != NULL && model->vtbl->subscribe != NULL) {
        r = model->vtbl->subscribe(model, lnv_wtv_on_model_changed_, st, &new_tok);
        if (r != LNV_OK) return r;
    }
    lnv_wtv_mot_clear_(ui, st);
    st->mot_last_scroll = 0.0;
    if (!lnv_wtv_unbind_all_pool_(ui, st)) {
        if (model != NULL && new_tok != 0ull && model->vtbl->unsubscribe != NULL) {
            model->vtbl->unsubscribe(model, new_tok);
        }
        return LNV_ERR_STALE_HANDLE;
    }
    old = st->model;
    old_tok = st->model_token;
    lnv_hashmap_u64_clear(&st->expanded_set);
    lnv_hashmap_u64_clear(&st->selected_set);
    st->primary_selected = 0ull;
    st->anchor_node_id = 0ull;
    st->model = model;
    st->model_token = new_tok;
    st->model_gen++;
    st->struct_version++;
    st->row_count = 0u; /* those of the old model, which must not stay if there is no memory for the others */
    st->single_on_release = false;
    if (ui->drag != NULL) ui->drag->hooks->rows_changed(ui, tree_view, NULL);
    r = lnv_wtv_rebuild_all_(ui, st);
    lnv_ui_mark_node_dirty_handle_(ui, tree_view,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER |
                                       LNV_UI_DIRTY_SEMANTICS);
    if (old != NULL && old_tok != 0ull && old->vtbl->unsubscribe != NULL) old->vtbl->unsubscribe(old, old_tok);
    return r;
}

LnvResult lnv_tree_view_set_model(LnvUi *ui, LnvNode tree_view, LnvTreeModel *model)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, tree_view, lnv_wtv_set_model_(ui, tree_view, model)) : r;
}

static LnvResult lnv_wtv_set_delegate_(LnvUi *ui, LnvNode tree_view, const LnvTreeViewDelegate *delegate)
{
    LnvUiTreeViewState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wtv_resolve_mutable_(ui, tree_view, "lnv_tree_view_set_delegate", &st, &n);
    if (r != LNV_OK) return r;
    if (st->pool_lock_depth > 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_tree_view_set_delegate: called while rows are being unbound or destroyed");
    }
    if (delegate != NULL && delegate->size < sizeof(LnvTreeViewDelegate)) return LNV_ERR_INVALID_ARGUMENT;
    if (ui->drag != NULL) ui->drag->hooks->rows_unmake(ui, tree_view);
    lnv_wtv_mot_clear_(ui, st);
    lnv_wtv_destroy_pool_(ui, st);
    n = lnv_ui_get_node_(ui, tree_view);
    if (n == NULL || n->widget_state == NULL) return LNV_ERR_STALE_HANDLE;
    st = (LnvUiTreeViewState_ *)n->widget_state;
    st->struct_version++;
    if (delegate == NULL) {
        st->delegate = lnv_tree_view_delegate_default();
        st->has_delegate = false;
    } else {
        st->delegate = *delegate;
        st->has_delegate = true;
    }
    lnv_ui_mark_node_dirty_handle_(ui, tree_view,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_tree_view_set_delegate(LnvUi *ui, LnvNode tree_view, const LnvTreeViewDelegate *delegate)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, tree_view, lnv_wtv_set_delegate_(ui, tree_view, delegate)) : r;
}

static LnvResult lnv_wtv_expand_(LnvUi *ui, LnvNode tree_view, uint64_t node_id)
{
    LnvUiTreeViewState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wtv_resolve_mutable_(ui, tree_view, "lnv_tree_view_expand", &st, &n);
    uint64_t dummy = 0ull;
    int32_t pos;
    if (r != LNV_OK) return r;
    if (node_id == LNV_TREE_ROOT_ID) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_hashmap_u64_get(&st->expanded_set, node_id, &dummy)) return LNV_OK;
    lnv_wtv_mot_begin_(ui, n, st, false);

    if (st->tree_dirty) {
        r = lnv_hashmap_u64_set(&st->expanded_set, node_id, 1ull);
        if (r != LNV_OK) return r;
        r = lnv_wtv_rebuild_all_atomic_(ui, st);
        if (r != LNV_OK) {
            (void)lnv_hashmap_u64_remove(&st->expanded_set, node_id, &dummy);
            return r;
        }
    } else {
        pos = lnv_wtv_find_visible_(st, node_id);
        if (pos >= 0 && st->rows[pos].has_children && !st->rows[pos].expanded) {
            uint64_t anc[LNV_TREE_MAX_DEPTH];
            uint32_t target_d = st->rows[pos].depth;
            LnvWtvRow_ *sub = NULL;
            uint32_t sub_count = 0u, sub_cap = 0u;
            const uint64_t ver = st->struct_version;
            const LnvTreeModel *model = st->model;
            int32_t walk = pos;
            uint32_t cur_d = target_d;
            memset(anc, 0, sizeof(anc));
            anc[cur_d] = node_id;
            while (walk > 0 && cur_d > 0u) {
                --walk;
                if (st->rows[walk].depth < cur_d) {
                    cur_d = st->rows[walk].depth;
                    anc[cur_d] = st->rows[walk].node_id;
                }
            }
            if (target_d + 1u >= LNV_TREE_MAX_DEPTH) {
                return LNV_ERR_INVALID_DATA;
            }
            r = lnv_wtv_collect_subtree_(ui->alloc, st, node_id, target_d + 1u, anc, target_d + 1u, &sub, &sub_count, &sub_cap);
            if (st->model != model) { /* `node_id` was a node of the one before */
                lnv_wtv_free_rows_(ui->alloc, sub, sub_cap);
                return LNV_OK;
            }
            if (r != LNV_OK) {
                if (sub != NULL) {
                    lnv_free(ui->alloc, sub, (size_t)sub_cap * sizeof(LnvWtvRow_), LNV_ALIGNOF(LnvWtvRow_));
                }
                return r;
            }
            if (st->struct_version != ver) { /* the model has changed the tree while it was read: read it all again */
                lnv_wtv_free_rows_(ui->alloc, sub, sub_cap);
                sub = NULL;
                sub_count = 0u;
                st->tree_dirty = true;
            }
            if (sub_count > 0u) {
                r = lnv_wtv_rows_ensure_(ui->alloc, st->max_rows, &st->rows, &st->row_cap, st->row_count + sub_count);
                if (r != LNV_OK) {
                    lnv_free(ui->alloc, sub, (size_t)sub_cap * sizeof(LnvWtvRow_), LNV_ALIGNOF(LnvWtvRow_));
                    return r;
                }
            }
            r = lnv_hashmap_u64_set(&st->expanded_set, node_id, 1ull);
            if (r != LNV_OK) {
                if (sub != NULL) {
                    lnv_free(ui->alloc, sub, (size_t)sub_cap * sizeof(LnvWtvRow_), LNV_ALIGNOF(LnvWtvRow_));
                }
                return r;
            }
            if (sub_count > 0u) {
                memmove(st->rows + pos + 1 + sub_count, st->rows + pos + 1,
                        (size_t)(st->row_count - (uint32_t)pos - 1u) * sizeof(LnvWtvRow_));
                memcpy(st->rows + pos + 1, sub, (size_t)sub_count * sizeof(LnvWtvRow_));
                st->row_count += sub_count;
                if (ui->motion != NULL && st->mot_batch_open) {
                    ui->motion->hooks->rows_mark(ui, st->self_node, 1u, NULL, 0u, sub, sub_count);
                }
            }
            if (!st->tree_dirty) st->rows[pos].expanded = true;
            st->struct_version++;
            if (ui->drag != NULL) ui->drag->hooks->nodes_changed(ui, st->self_node);
            if (sub != NULL) {
                lnv_free(ui->alloc, sub, (size_t)sub_cap * sizeof(LnvWtvRow_), LNV_ALIGNOF(LnvWtvRow_));
            }
        } else {
            r = lnv_hashmap_u64_set(&st->expanded_set, node_id, 1ull);
            if (r != LNV_OK) return r;
            st->struct_version++; /* the rows may be read just now (lnv_wtv_rebuild_) */
        }
    }
    lnv_ui_mark_node_dirty_handle_(ui, tree_view,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER |
                                       LNV_UI_DIRTY_SEMANTICS);
    return LNV_OK;
}

LnvResult lnv_tree_view_expand(LnvUi *ui, LnvNode tree_view, uint64_t node_id)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, tree_view, lnv_wtv_expand_(ui, tree_view, node_id)) : r;
}

static LnvResult lnv_wtv_collapse_(LnvUi *ui, LnvNode tree_view, uint64_t node_id)
{
    LnvUiTreeViewState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wtv_resolve_mutable_(ui, tree_view, "lnv_tree_view_collapse", &st, &n);
    uint64_t dummy = 0ull;
    int32_t pos;
    if (r != LNV_OK) return r;
    if (node_id == LNV_TREE_ROOT_ID) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_hashmap_u64_remove(&st->expanded_set, node_id, &dummy)) return LNV_OK;
    lnv_wtv_mot_begin_(ui, n, st, false);
    st->struct_version++; /* the rows may be read just now (lnv_wtv_rebuild_) */

    if (!st->tree_dirty) {
        pos = lnv_wtv_find_visible_(st, node_id);
        if (pos >= 0 && st->rows[pos].expanded) {
            uint32_t end = (uint32_t)pos + 1u;
            uint32_t d = st->rows[pos].depth;
            while (end < st->row_count && st->rows[end].depth > d) ++end;
            if (end > (uint32_t)pos + 1u) {
                uint32_t rem = end - ((uint32_t)pos + 1u);
                memmove(st->rows + pos + 1, st->rows + end,
                        (size_t)(st->row_count - end) * sizeof(LnvWtvRow_));
                st->row_count -= rem;
            }
            st->rows[pos].expanded = false;
            if (ui->drag != NULL) ui->drag->hooks->nodes_changed(ui, st->self_node);
        }
    }
    lnv_ui_mark_node_dirty_handle_(ui, tree_view,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER |
                                       LNV_UI_DIRTY_SEMANTICS);
    return LNV_OK;
}

LnvResult lnv_tree_view_collapse(LnvUi *ui, LnvNode tree_view, uint64_t node_id)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, tree_view, lnv_wtv_collapse_(ui, tree_view, node_id)) : r;
}

LnvResult lnv_tree_view_is_expanded(const LnvUi *ui, LnvNode tree_view, uint64_t node_id, bool *out_expanded)
{
    LnvUiTreeViewState_ *st = NULL;
    LnvResult r;
    uint64_t dummy = 0ull;
    if (out_expanded == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wtv_resolve_(ui, tree_view, &st, NULL);
    if (r != LNV_OK) return r;
    *out_expanded = lnv_hashmap_u64_get(&st->expanded_set, node_id, &dummy);
    return LNV_OK;
}

static LnvResult lnv_wtv_visible_count_(const LnvUi *ui, LnvNode tree_view, uint32_t *out_count)
{
    LnvUiTreeViewState_ *st = NULL;
    LnvResult r;
    if (out_count == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wtv_resolve_(ui, tree_view, &st, NULL);
    if (r != LNV_OK) return r;
    if (!lnv_wtv_rows_are_there_(ui->self_mut, st)) return LNV_ERR_OUT_OF_MEMORY;
    *out_count = st->row_count;
    return LNV_OK;
}

LnvResult lnv_tree_view_visible_count(const LnvUi *ui, LnvNode tree_view, uint32_t *out_count)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, tree_view, lnv_wtv_visible_count_(ui, tree_view, out_count)) : r;
}

static LnvResult lnv_wtv_get_visible_node_(const LnvUi *ui, LnvNode tree_view,
                                           uint32_t visible_index, uint64_t *out_node_id,
                                           uint32_t *out_depth)
{
    LnvUiTreeViewState_ *st = NULL;
    LnvResult r;
    if (out_node_id == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wtv_resolve_(ui, tree_view, &st, NULL);
    if (r != LNV_OK) return r;
    if (!lnv_wtv_rows_are_there_(ui->self_mut, st)) return LNV_ERR_OUT_OF_MEMORY;
    if (visible_index >= st->row_count) return LNV_ERR_NOT_FOUND;
    *out_node_id = st->rows[visible_index].node_id;
    if (out_depth != NULL) *out_depth = st->rows[visible_index].depth;
    return LNV_OK;
}

LnvResult lnv_tree_view_get_visible_node(const LnvUi *ui, LnvNode tree_view,
                                         uint32_t visible_index, uint64_t *out_node_id,
                                         uint32_t *out_depth)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, tree_view,
                                                 lnv_wtv_get_visible_node_(ui, tree_view, visible_index, out_node_id, out_depth)) : r;
}

static LnvResult lnv_wtv_select_node_(LnvUi *ui, LnvNode tree_view, uint64_t node_id, bool clear_others)
{
    LnvUiTreeViewState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wtv_resolve_mutable_(ui, tree_view, "lnv_tree_view_select_node", &st, &n);
    if (r != LNV_OK) return r;
    st->single_on_release = false; /* while a node is pressed as well: what the application or a key selects counts */
    if (clear_others) {
        if (node_id != LNV_TREE_ROOT_ID) {
            LnvHashMapU64 next;
            lnv_hashmap_u64_init(&next, ui->alloc);
            r = lnv_hashmap_u64_set(&next, node_id, 1ull);
            if (r != LNV_OK) {
                lnv_hashmap_u64_destroy(&next);
                return r;
            }
            lnv_hashmap_u64_destroy(&st->selected_set);
            st->selected_set = next;
            st->primary_selected = node_id;
            st->anchor_node_id = node_id;
        } else {
            lnv_hashmap_u64_clear(&st->selected_set);
            st->primary_selected = 0ull;
            st->anchor_node_id = 0ull;
        }
    } else if (node_id != LNV_TREE_ROOT_ID) {
        r = lnv_hashmap_u64_set(&st->selected_set, node_id, 1ull);
        if (r != LNV_OK) return r;
        st->primary_selected = node_id;
        st->anchor_node_id = node_id;
    }
    lnv_wtv_emit_selection_change_(ui, tree_view, st);
    lnv_ui_mark_node_dirty_handle_(ui, tree_view, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    return LNV_OK;
}

LnvResult lnv_tree_view_select_node(LnvUi *ui, LnvNode tree_view, uint64_t node_id, bool clear_others)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, tree_view,
                                                 lnv_wtv_select_node_(ui, tree_view, node_id, clear_others)) : r;
}

LnvResult lnv_tree_view_get_selected(const LnvUi *ui, LnvNode tree_view,
                                     uint64_t *out_ids, uint32_t max_ids, uint32_t *out_total)
{
    LnvUiTreeViewState_ *st = NULL;
    LnvResult r;
    size_t cursor = 0u;
    uint64_t k = 0ull, v = 0ull;
    uint32_t total = 0u;
    if (out_total == NULL || (out_ids == NULL && max_ids > 0u)) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wtv_resolve_(ui, tree_view, &st, NULL);
    if (r != LNV_OK) return r;
    while (lnv_hashmap_u64_next(&st->selected_set, &cursor, &k, &v)) {
        if (out_ids != NULL && total < max_ids) out_ids[total] = k;
        total++;
    }
    *out_total = total;
    return LNV_OK;
}

static void lnv_wtv_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiTreeViewState_ *st = (LnvUiTreeViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL || prop != LNV_PROP_SCROLL_OFFSET) return;
    if (st->syncing_scroll_prop) {
        st->syncing_scroll_prop = false;
        return;
    }
    {
        float py = lnv_wtv_scroll_y_prop_(self->ui, n);
        /* Keep double precision when a binding echoes back the rounded float written by set_scroll_y_ (KI-051). */
        if (py != (float)st->scroll_y_d) st->scroll_y_d = (double)py;
    }
}

/* ==== Registration =========================================================================== */

static const LnvUiCallbacksSem_ lnv_cb_tree_view_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wtv_init_, lnv_wtv_fini_, lnv_wtv_measure_, lnv_wtv_arrange_, lnv_wtv_draw_,
    lnv_wtv_event_, lnv_wtv_semantics_, lnv_wtv_prop_changed_, NULL,
    lnv_wtv_sem_virtual_children_, lnv_wtv_sem_info_, lnv_wtv_sem_action_,
    lnv_wtv_sem_focused_sub_, lnv_wtv_sem_hit_test_sub_
};

static const LnvUiClassHooks_ lnv_hooks_tree_view_ = {true, NULL, NULL, NULL,
                                                       lnv_wtv_scroll_range_, lnv_wtv_scroll_by_,
                                                       NULL, lnv_wtv_scroll_bars_, NULL, NULL, NULL, NULL, NULL, NULL,
                                                       lnv_wtv_draw_more_, NULL};

LnvResult lnv_ui_register_widget_tree_view(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_tree_view_, &lnv_cb_tree_view_,
                                             sizeof(LnvUiTreeViewState_),
                                             LNV_ALIGNOF(LnvUiTreeViewState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_TREE_VIEW, &lnv_hooks_tree_view_);
    return r;
}
