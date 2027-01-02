/*
 * Lunivect UI Pro - Virtualized TableView widget (1M+ rows, sticky headers, column resize,
 * non-blocking background column sorting with epoch cancellation; T5-UI-06, RFC-0023 §2.5).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_pro.h"

#include <stdio.h>
#include <math.h>
#include <string.h>

#define LNV_WTB_MAX_COLUMNS 256u
#define LNV_WTB_MAX_TITLE_BYTES 1024u
#define LNV_WTB_RESIZE_HIT_HALF_DIP 4.0f
#define LNV_WTB_DRAG_THRESHOLD_DIP 5.0f
#define LNV_WTB_COL_STEP_DIP 16.0f

typedef struct LnvWtbColumn_ {
    LnvTableColumnDesc desc;
    char *title_copy;
    size_t title_len;
    LnvUiTextCache_ title_tc;
} LnvWtbColumn_;

typedef struct LnvWtbCellSlot_ {
    uint32_t column_id;
    LnvNode node;
    bool in_use;
    bool keep;
    bool bound_valid;
    bool bound_dirty;
    uint32_t bound_row;
    uint64_t bound_key;
    bool bound_selected;
    bool bound_is_primary;
    bool bound_focused;
    bool bound_col_focused;
} LnvWtbCellSlot_;

typedef struct LnvWtbColMenuCtx_ {
    LnvUi *ui;
    LnvNode table_view;
    LnvNode popup;
    uint32_t column_id;
} LnvWtbColMenuCtx_;

typedef struct LnvUiTableViewState_ {
    LnvListModel *model;
    uint64_t model_token;
    uint32_t row_count;

    LnvWtbColumn_ *columns;
    uint32_t col_count;
    uint32_t col_cap;

    LnvTableCellDelegate delegate;
    bool has_delegate;

    /* Keyed by stable item_key(model, row) so selection survives sorts via index_of_key. */
    LnvHashMapU64 selected_keys;
    uint32_t primary_selected;
    uint64_t primary_key;
    uint32_t anchor_row;
    uint32_t focused_col_id;

    /* Non-blocking sort state. */
    uint32_t sort_col_id;
    LnvSortDirection sort_dir;
    uint64_t sort_epoch;
    uint64_t committed_epoch;
    bool sort_pending;

    /* Column resize, header drag-reorder, and right-click visibility menu state. */
    bool resizing;
    bool resize_changed;
    uint32_t resize_col_idx;
    uint64_t resize_ptr_id;
    float resize_start_x;
    float resize_start_w;

    bool hdr_dragging;
    bool hdr_drag_moved;
    uint32_t hdr_drag_col_idx;
    uint32_t hdr_drag_col_id;
    uint32_t hdr_drag_target_idx;
    float hdr_drag_start_x;
    uint64_t hdr_drag_ptr_id;

    LnvNode col_menu_popup;
    LnvWtbColMenuCtx_ *col_menu_ctxs;
    uint32_t col_menu_ctx_count;

    int32_t hovered_row;
    int32_t hovered_col;
    bool over_edge;        /* of a column that can be resized */
    float last_body_h;
    LnvVec2 content_size;  /* the bounds without the padding, valid once laid_out */
    bool laid_out;
    bool sb_v_visible;
    bool sb_h_visible;
    float bar_space;       /* what a bar takes from the cells: 0 for overlay bars */

    /* Recycled cell pool (sized only to visible rows * visible columns). */
    LnvWtbCellSlot_ *pool;
    uint32_t pool_count;
    uint32_t pool_cap;

    uint64_t struct_version;
    uint32_t taking_in;    /* > 0: a change of the model, whose rows have other numbers than these already */
    uint32_t unbinding;    /* > 0: cells go back to the delegate, which has to be the same afterwards */
    bool needs_rebind_all;
    bool bound_rtl; /* the direction the cells were bound for */
    uint8_t last_focus_ring_mode; /* 0=none, 1=row, 2=outer (for deterministic focus-ring tests) */
    bool single_on_release; /* the primary row was pressed, one of several selected ones: they may be dragged now */
    LnvNode self_node;
    LnvUi *self_ui;
    LnvStrBuf row_name;    /* what the row says that a screen reader has asked for last */
    double scroll_x_d;
    double scroll_y_d;
    bool syncing_scroll_prop;
} LnvUiTableViewState_;

/* `from_y`: what is right below the header; negative while the rows begin further down. */
static void lnv_wtb_row_range_(double from_y, float view_h, float row_h, uint32_t row_count,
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

static int32_t lnv_wtb_find_col_idx_(const LnvUiTableViewState_ *st, uint32_t col_id)
{
    uint32_t i;
    for (i = 0u; i < st->col_count; ++i) {
        if (st->columns[i].desc.column_id == col_id) return (int32_t)i;
    }
    return -1;
}

static uint32_t lnv_wtb_visible_col_count_(const LnvUiTableViewState_ *st)
{
    uint32_t i, vc = 0u;
    for (i = 0u; i < st->col_count; ++i) {
        if (!st->columns[i].desc.hidden) ++vc;
    }
    return vc;
}

static int32_t lnv_wtb_ensure_focused_col_(LnvUiTableViewState_ *st)
{
    int32_t idx = lnv_wtb_find_col_idx_(st, st->focused_col_id);
    uint32_t i;
    if (idx >= 0 && !st->columns[idx].desc.hidden) return idx;
    for (i = 0u; i < st->col_count; ++i) {
        if (!st->columns[i].desc.hidden) {
            st->focused_col_id = st->columns[i].desc.column_id;
            return (int32_t)i;
        }
    }
    return -1;
}

static void lnv_wtb_close_col_menu_(LnvUi *ui, LnvUiTableViewState_ *st, bool destroy_popup)
{
    if (st->col_menu_popup.id != 0u) {
        if (lnv_ui_get_node_(ui, st->col_menu_popup) != NULL) {
            lnv_ui_close_popup(ui, st->col_menu_popup);
            if (destroy_popup) lnv_node_destroy(ui, st->col_menu_popup);
        }
        st->col_menu_popup.id = 0u;
    }
    if (destroy_popup && st->col_menu_ctxs != NULL) {
        lnv_free(ui->alloc, st->col_menu_ctxs,
                 (size_t)st->col_menu_ctx_count * sizeof(LnvWtbColMenuCtx_), LNV_ALIGNOF(LnvWtbColMenuCtx_));
        st->col_menu_ctxs = NULL;
        st->col_menu_ctx_count = 0u;
    }
}

static void lnv_wtb_emit_col_state_change_(LnvUi *ui, LnvNode table_view)
{
    lnv_uisem_notify_parts_structure_(ui, table_view);
    (void)lnv_uiev_dispatch_ext_(ui, table_view, LNV_UI_EVENT_COLUMN_STATE_CHANGE, LNV_ROUTING_BUBBLE, NULL);
    lnv_ui_mark_node_dirty_handle_(ui, table_view, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
}

static void lnv_wtb_reorder_col_(LnvUiTableViewState_ *st, uint32_t from_idx, uint32_t to_idx)
{
    LnvWtbColumn_ moved;
    if (from_idx >= st->col_count || to_idx >= st->col_count || from_idx == to_idx) return;
    moved = st->columns[from_idx];
    if (from_idx < to_idx) {
        memmove(&st->columns[from_idx], &st->columns[from_idx + 1u],
                (size_t)(to_idx - from_idx) * sizeof(LnvWtbColumn_));
    } else {
        memmove(&st->columns[to_idx + 1u], &st->columns[to_idx],
                (size_t)(from_idx - to_idx) * sizeof(LnvWtbColumn_));
    }
    st->columns[to_idx] = moved;
    st->struct_version++;
}

static LnvResult lnv_wtb_resolve_(const LnvUi *ui, LnvNode node, LnvUiTableViewState_ **out_st,
                                  const LnvUiNode_ **out_n)
{
    const LnvUiNode_ *n;
    LnvUiTableViewState_ *st;
    LnvResult r;
    if (ui == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    st = (LnvUiTableViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_TABLE_VIEW);
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (out_st != NULL) *out_st = st;
    if (out_n != NULL) *out_n = n;
    return LNV_OK;
}

/* The same for a function that changes something. */
static LnvResult lnv_wtb_resolve_mutable_(LnvUi *ui, LnvNode node, const char *fn,
                                          LnvUiTableViewState_ **out_st, const LnvUiNode_ **out_n)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_check_mutable_(ui, fn);
    return r == LNV_OK ? lnv_wtb_resolve_(ui, node, out_st, out_n) : r;
}

static uint64_t lnv_wtb_row_key_(const LnvListModel *model, uint32_t row_index)
{
    if (model != NULL && model->vtbl != NULL && model->vtbl->item_key != NULL) {
        return model->vtbl->item_key(model, row_index);
    }
    return (uint64_t)row_index + 1ull;
}

/* The model can change the rows or the selection while it is asked: then it is asked for the row that is it now. */
static void lnv_wtb_ask_primary_key_(LnvUiTableViewState_ *st)
{
    uint32_t tries;
    for (tries = 0u; tries < 4u; ++tries) {
        const LnvListModel *model = st->model;
        const uint32_t row = st->primary_selected;
        const uint64_t key = row != LNV_LIST_NO_INDEX ? lnv_wtb_row_key_(model, row) : 0ull;
        if (st->model != model || st->primary_selected != row) continue;
        st->primary_key = key;
        return;
    }
    st->primary_key = 0ull;
}

static uint32_t lnv_wtb_model_count_(const LnvListModel *model)
{
    uint32_t c;
    if (model == NULL || model->vtbl == NULL || model->vtbl->count == NULL) return 0u;
    c = model->vtbl->count(model);
    if (c > LNV_LIST_MAX_ITEMS) c = LNV_LIST_MAX_ITEMS;
    return c;
}

static float lnv_wtb_float_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop_id, float fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop_id);
    LnvValue v;
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) return v.u.f;
    }
    return fallback;
}

static uint32_t lnv_wtb_selection_mode_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_SELECTION_MODE);
    LnvValue v;
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_ENUM) return v.u.bits;
    }
    return 1u; /* single */
}

static bool lnv_wtb_show_header_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_SHOW_HEADER);
    LnvValue v;
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_BOOL) return v.u.b;
    }
    return true;
}

static LnvVec2 lnv_wtb_scroll_offset_prop_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_SCROLL_OFFSET);
    LnvValue v;
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_POINT) {
            LnvVec2 p = v.u.vec2;
            if (!isfinite(p.x) || p.x < 0.0f) p.x = 0.0f;
            if (!isfinite(p.y) || p.y < 0.0f) p.y = 0.0f;
            return p;
        }
    }
    return lnv_vec2(0.0f, 0.0f);
}

static void lnv_wtb_scroll_d_(const LnvUi *ui, const LnvUiNode_ *n, double *out_x, double *out_y)
{
    const LnvUiTableViewState_ *st = n != NULL ? (const LnvUiTableViewState_ *)n->widget_state : NULL;
    double sx = st != NULL ? st->scroll_x_d : 0.0;
    double sy = st != NULL ? st->scroll_y_d : 0.0;
    if (n != NULL && n->first_anim_slot != LNV_UI_ANIM_SLOT_NONE) {
        LnvVec2 p = lnv_wtb_scroll_offset_prop_(ui, n);
        if (p.x != (float)sx) sx = (double)p.x;
        if (p.y != (float)sy) sy = (double)p.y;
    }
    if (out_x != NULL) *out_x = sx;
    if (out_y != NULL) *out_y = sy;
}

static bool lnv_wtb_write_scroll_prop_(LnvUi *ui, LnvNode table_view, LnvUiTableViewState_ *st, LnvVec2 offset)
{
    const LnvUiNode_ *n2;
    bool ok;
    st->syncing_scroll_prop = true;
    ok = lnv_uiscroll_write_(ui, table_view, offset);
    n2 = lnv_ui_get_node_(ui, table_view);
    if (n2 == NULL || n2->widget_state == NULL) return false;
    ((LnvUiTableViewState_ *)n2->widget_state)->syncing_scroll_prop = false;
    return ok;
}

static void lnv_wtb_free_columns_(LnvUi *ui, LnvUiTableViewState_ *st)
{
    uint32_t i;
    if (st->columns == NULL) return;
    for (i = 0u; i < st->col_count; ++i) {
        lnv_w_text_cache_fini_(ui, &st->columns[i].title_tc);
        if (st->columns[i].title_copy != NULL) {
            lnv_free(ui->alloc, st->columns[i].title_copy, st->columns[i].title_len + 1u, 1u);
            st->columns[i].title_copy = NULL;
        }
    }
    lnv_free(ui->alloc, st->columns, (size_t)st->col_cap * sizeof(LnvWtbColumn_), LNV_ALIGNOF(LnvWtbColumn_));
    st->columns = NULL;
    st->col_count = 0u;
    st->col_cap = 0u;
}

/* Returns false if the application has destroyed the table meanwhile. */
static bool lnv_wtb_unbind_slots_(LnvUi *ui, LnvUiTableViewState_ *st, bool only_unkept)
{
    uint32_t i;
    LnvNode self_h = st->self_node;
    uint32_t saved_lay = ui->in_layout_depth;
    bool live = true;
    ui->in_layout_depth = 0u;
    for (i = 0u; live && i < st->pool_count; ++i) {
        if (st->pool[i].in_use && (!only_unkept || !st->pool[i].keep)) {
            LnvNode cn_h = st->pool[i].node;
            uint32_t col_id = st->pool[i].column_id;
            st->pool[i].in_use = false;
            st->pool[i].keep = false;
            st->pool[i].bound_valid = false;
            st->pool[i].bound_dirty = false;
            st->pool[i].bound_row = LNV_LIST_NO_INDEX;
            st->pool[i].bound_key = 0ull;
            if (st->has_delegate && st->delegate.unbind_cell != NULL) {
                st->unbinding++;
                st->delegate.unbind_cell(ui, cn_h, col_id, st->delegate.user);
                if (lnv_ui_get_node_(ui, self_h) != NULL) st->unbinding--;
            }
            if (lnv_ui_get_node_(ui, cn_h) != NULL) {
                (void)lnv_node_set_enum(ui, cn_h, LNV_PROP_VISIBILITY, 2u);
            }
            live = lnv_ui_get_node_(ui, self_h) != NULL;
        }
    }
    ui->in_layout_depth = saved_lay;
    return live;
}

static bool lnv_wtb_unbind_all_pool_(LnvUi *ui, LnvUiTableViewState_ *st)
{
    return lnv_wtb_unbind_slots_(ui, st, false);
}

/* The table has no cells already when the application hears of it, which may do anything to the table. */
static void lnv_wtb_clear_pool_(LnvUi *ui, LnvUiTableViewState_ *st)
{
    LnvWtbCellSlot_ *pool = st->pool;
    const LnvTableCellDelegate delegate = st->delegate;
    const bool unbind = st->has_delegate && delegate.unbind_cell != NULL;
    const uint32_t count = st->pool_count, cap = st->pool_cap, saved_lay = ui->in_layout_depth;
    uint32_t i;
    st->pool = NULL;
    st->pool_count = 0u;
    st->pool_cap = 0u;
    ui->in_layout_depth = 0u;
    st->unbinding++; /* the callers see to it that the table stays until they are through */
    for (i = 0u; i < count && unbind; ++i) {
        if (pool[i].in_use) delegate.unbind_cell(ui, pool[i].node, pool[i].column_id, delegate.user);
    }
    st->unbinding--;
    ui->in_layout_depth = saved_lay;
    for (i = 0u; i < count; ++i) {
        lnv_uitree_detach_internal_(ui, pool[i].node);
        (void)lnv_node_destroy(ui, pool[i].node);
    }
    if (pool != NULL) lnv_free(ui->alloc, pool, (size_t)cap * sizeof(LnvWtbCellSlot_), LNV_ALIGNOF(LnvWtbCellSlot_));
}

static int32_t lnv_wtb_find_active_cell_(const LnvUiTableViewState_ *st, uint32_t col_id, uint32_t row_index)
{
    uint32_t i;
    for (i = 0u; i < st->pool_count; ++i) {
        if (st->pool[i].in_use && st->pool[i].column_id == col_id && st->pool[i].bound_row == row_index) {
            return (int32_t)i;
        }
    }
    return -1;
}

static int32_t lnv_wtb_acquire_cell_idx_(LnvUi *ui, LnvUiTableViewState_ *st, uint32_t col_id, uint32_t row_index,
                                         uint64_t expected_ver)
{
    uint32_t i;
    LnvNode created = {0u};
    LnvNode self_h = st->self_node;
    uint32_t saved_lay = ui->in_layout_depth;
    LnvResult r;
    ui->in_layout_depth = 0u;
    for (i = 0u; i < st->pool_count; ++i) {
        if (!st->pool[i].in_use && st->pool[i].column_id == col_id) {
            st->pool[i].in_use = true;
            st->pool[i].keep = true;
            st->pool[i].bound_valid = false;
            st->pool[i].bound_dirty = false;
            st->pool[i].bound_row = row_index;
            st->pool[i].bound_key = 0ull;
            (void)lnv_node_set_enum(ui, st->pool[i].node, LNV_PROP_VISIBILITY, 0u);
            ui->in_layout_depth = saved_lay;
            return (int32_t)i;
        }
    }
    if (!st->has_delegate || st->delegate.create_cell == NULL) {
        ui->in_layout_depth = saved_lay;
        return -1;
    }
    r = st->delegate.create_cell(ui, col_id, st->delegate.user, &created);
    if (r != LNV_OK || created.id == 0u) {
        lnv_uilay_failed_(ui, self_h, r);
        ui->in_layout_depth = saved_lay;
        return -1;
    }
    /* Re-validate widget liveness and structural version after create_cell callback (KI-179). */
    {
        const LnvUiNode_ *sn = lnv_ui_get_node_(ui, self_h);
        if (sn == NULL || sn->widget_state == NULL) {
            if (lnv_ui_get_node_(ui, created) != NULL) (void)lnv_node_destroy(ui, created);
            ui->in_layout_depth = saved_lay;
            return -1;
        }
        st = (LnvUiTableViewState_ *)sn->widget_state;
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
    if (st->pool_count == st->pool_cap) {
        uint32_t ncap = (st->pool_cap == 0u) ? 64u : st->pool_cap * 2u;
        LnvWtbCellSlot_ *np = (LnvWtbCellSlot_ *)lnv_realloc(
            ui->alloc, st->pool, (size_t)st->pool_cap * sizeof(LnvWtbCellSlot_),
            (size_t)ncap * sizeof(LnvWtbCellSlot_), LNV_ALIGNOF(LnvWtbCellSlot_));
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
    memset(&st->pool[i], 0, sizeof(st->pool[i]));
    st->pool[i].column_id = col_id;
    st->pool[i].node = created;
    st->pool[i].in_use = true;
    st->pool[i].keep = true;
    st->pool[i].bound_row = row_index;
    (void)lnv_node_set_enum(ui, created, LNV_PROP_VISIBILITY, 0u);
    ui->in_layout_depth = saved_lay;
    return (int32_t)i;
}

/* Asks the model how many rows there are. Returns false if the application has given the table another model meanwhile:
 * then lnv_table_view_set_model has done all that there is to do. */
static bool lnv_wtb_count_rows_(LnvUiTableViewState_ *st)
{
    const LnvListModel *model = st->model;
    const uint32_t count = lnv_wtb_model_count_(model);
    if (st->model != model) return false;
    st->row_count = count;
    return true;
}

static void lnv_wtb_remap_selection_on_reset_(LnvUiTableViewState_ *st)
{
    const LnvListModel *model = st->model;
    size_t cursor = 0u;
    uint64_t k = 0ull, v = 0ull;
    uint32_t first_found = LNV_LIST_NO_INDEX;
    uint64_t first_key = 0ull;
    uint64_t kept_primary = LNV_LIST_NO_INDEX;
    uint64_t kept_primary_key = 0ull;
    uint64_t *dead = NULL;
    size_t dead_count = 0u, dead_cap = 0u, i;

    if (st->model == NULL || st->model->vtbl == NULL || st->model->vtbl->index_of_key == NULL) {
        lnv_hashmap_u64_clear(&st->selected_keys);
        st->primary_selected = LNV_LIST_NO_INDEX;
        st->primary_key = 0ull;
        return;
    }

    while (lnv_hashmap_u64_next(&st->selected_keys, &cursor, &k, &v)) {
        uint32_t idx = model->vtbl->index_of_key(model, k);
        if (st->model != model) break; /* the new one has no selection */
        if (idx < st->row_count) {
            if (first_found == LNV_LIST_NO_INDEX) {
                first_found = idx;
                first_key = k;
            }
            if (v == 2ull) {
                kept_primary = idx;
                kept_primary_key = k;
            }
        } else {
            if (dead_count == dead_cap) {
                size_t ncap = (dead_cap == 0u) ? 16u : dead_cap * 2u;
                size_t ob = 0u, nb = 0u;
                if (!lnv_mul_overflow_size(dead_cap, sizeof(uint64_t), &ob) &&
                    !lnv_mul_overflow_size(ncap, sizeof(uint64_t), &nb)) {
                    uint64_t *nd = (uint64_t *)lnv_realloc(st->self_ui->alloc, dead, ob, nb, LNV_ALIGNOF(uint64_t));
                    if (nd != NULL) {
                        dead = nd;
                        dead_cap = ncap;
                    }
                }
            }
            if (dead_count < dead_cap) dead[dead_count++] = k;
        }
    }
    for (i = 0u; i < dead_count; ++i) {
        uint64_t dv = 0ull;
        (void)lnv_hashmap_u64_remove(&st->selected_keys, dead[i], &dv);
    }
    if (dead != NULL) {
        lnv_free(st->self_ui->alloc, dead, dead_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    }
    if (st->model != model) return;
    if (kept_primary != LNV_LIST_NO_INDEX) {
        st->primary_selected = (uint32_t)kept_primary;
        st->primary_key = kept_primary_key;
    } else {
        st->primary_selected = first_found;
        st->primary_key = first_key;
    }
}

/* The rows from `from` on may be other rows now. The cells are found by row number, and a key can come back with other
 * contents, so all visible cells are bound again. Rows added below the visible ones cost nothing. */
static void lnv_wtb_rows_shifted_(LnvUiTableViewState_ *st, uint32_t from)
{
    uint32_t i;
    for (i = 0u; i < st->pool_count && !st->needs_rebind_all; ++i) {
        if (st->pool[i].in_use && st->pool[i].bound_row >= from) st->needs_rebind_all = true;
    }
}

/* Without item_key a row is known by its number, which changes when rows come, go or move. */
static void lnv_wtb_renumber_selection_(LnvUiTableViewState_ *st, const LnvListChange *change)
{
    const LnvAllocator *alloc = st->self_ui->alloc;
    LnvVec ranges, tmp;
    size_t cursor = 0u, i;
    uint64_t k = 0ull, v = 0ull;
    LnvResult r = LNV_OK;
    if (st->model == NULL || st->model->vtbl->item_key != NULL || lnv_hashmap_u64_count(&st->selected_keys) == 0u) return;
    lnv_vec_init(&ranges, alloc, sizeof(LnvUiListRange_), LNV_ALIGNOF(LnvUiListRange_));
    lnv_vec_init(&tmp, alloc, sizeof(LnvUiListRange_), LNV_ALIGNOF(LnvUiListRange_));
    while (r == LNV_OK && lnv_hashmap_u64_next(&st->selected_keys, &cursor, &k, &v)) {
        LnvUiListRange_ one;
        one.start = one.end = (uint32_t)(k - 1ull);
        r = lnv_vec_push(&ranges, &one);
    }
    if (r == LNV_OK) {
        lnv_w_list_ranges_sort_(&ranges);
        (void)lnv_w_list_ranges_change_(&ranges, &tmp, change);
        lnv_hashmap_u64_clear(&st->selected_keys); /* it has room for as many again */
        for (i = 0u; i < ranges.count; ++i) {
            LnvUiListRange_ one = *LNV_VEC_AT(&ranges, LnvUiListRange_, i);
            for (k = one.start; k <= one.end; ++k) (void)lnv_hashmap_u64_set(&st->selected_keys, k + 1ull, 1ull);
        }
    }
    lnv_vec_destroy(&ranges);
    lnv_vec_destroy(&tmp);
}

static void lnv_wtb_model_changed_(LnvUiTableViewState_ *st, const LnvListChange *change)
{
    LnvUiNode_ *n;
    LnvListChange reset;
    st->struct_version++;
    if (!lnv_wtb_count_rows_(st)) return;
    if (change != NULL && change->kind != LNV_LIST_CHANGE_RESET) { /* one that does not fit the rows says nothing about them */
        uint64_t end = (uint64_t)change->index + change->count;
        uint64_t rows = (uint64_t)st->row_count + (change->kind == LNV_LIST_CHANGE_REMOVE ? change->count : 0u);
        if (change->kind != LNV_LIST_CHANGE_UPDATE && change->count == 0u) return;
        if (change->kind != LNV_LIST_CHANGE_UPDATE &&
            (end > rows || (change->kind == LNV_LIST_CHANGE_MOVE && (uint64_t)change->to_index + change->count > rows))) {
            change = NULL;
        }
    }
    if (change == NULL) {
        memset(&reset, 0, sizeof(reset));
        reset.kind = LNV_LIST_CHANGE_RESET;
        change = &reset;
    }
    if (change->kind == LNV_LIST_CHANGE_INSERT || change->kind == LNV_LIST_CHANGE_REMOVE || change->kind == LNV_LIST_CHANGE_MOVE) {
        lnv_wtb_renumber_selection_(st, change);
    }
    if (change->kind == LNV_LIST_CHANGE_RESET) {
        st->needs_rebind_all = true;
        lnv_wtb_remap_selection_on_reset_(st);
    } else if (change->kind == LNV_LIST_CHANGE_UPDATE) {
        uint32_t i;
        uint64_t end = (uint64_t)change->index + (uint64_t)change->count;
        for (i = 0u; i < st->pool_count; ++i) {
            if (st->pool[i].in_use && (uint64_t)st->pool[i].bound_row >= (uint64_t)change->index &&
                (uint64_t)st->pool[i].bound_row < end) {
                st->pool[i].bound_dirty = true;
            }
        }
    } else if (change->kind == LNV_LIST_CHANGE_INSERT) {
        lnv_wtb_rows_shifted_(st, change->index);
        if (st->primary_selected != LNV_LIST_NO_INDEX && st->primary_selected >= change->index) {
            uint64_t next = (uint64_t)st->primary_selected + (uint64_t)change->count;
            st->primary_selected = (next < (uint64_t)st->row_count) ? (uint32_t)next
                                 : ((st->row_count > 0u) ? (st->row_count - 1u) : LNV_LIST_NO_INDEX);
        }
        if (st->anchor_row != LNV_LIST_NO_INDEX && st->anchor_row >= change->index) {
            uint64_t next = (uint64_t)st->anchor_row + (uint64_t)change->count;
            st->anchor_row = (next < (uint64_t)st->row_count) ? (uint32_t)next
                           : ((st->row_count > 0u) ? (st->row_count - 1u) : LNV_LIST_NO_INDEX);
        }
        if (st->primary_selected != LNV_LIST_NO_INDEX) lnv_wtb_ask_primary_key_(st);
    } else if (change->kind == LNV_LIST_CHANGE_MOVE) {
        lnv_wtb_rows_shifted_(st, change->index < change->to_index ? change->index : change->to_index);
        if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->index_of_key != NULL &&
            st->primary_key != 0ull) {
            uint32_t ni = st->model->vtbl->index_of_key(st->model, st->primary_key);
            st->primary_selected = (ni < st->row_count) ? ni : LNV_LIST_NO_INDEX;
        } else if (st->primary_selected != LNV_LIST_NO_INDEX && change->count > 0u) {
            uint32_t p = st->primary_selected;
            uint32_t src_end = change->index + change->count;
            if (p >= change->index && p < src_end) {
                uint64_t np = (uint64_t)change->to_index + (uint64_t)(p - change->index);
                st->primary_selected = (np < (uint64_t)st->row_count) ? (uint32_t)np : LNV_LIST_NO_INDEX;
            } else if (change->to_index > change->index && p >= src_end && p < change->to_index + change->count) {
                st->primary_selected = p - change->count;
            } else if (change->to_index < change->index && p >= change->to_index && p < change->index) {
                st->primary_selected = p + change->count;
            }
            lnv_wtb_ask_primary_key_(st); /* without item_key it is the number */
        }
        if (st->anchor_row != LNV_LIST_NO_INDEX && change->count > 0u) {
            uint32_t a = st->anchor_row;
            uint32_t src_end = change->index + change->count;
            if (a >= change->index && a < src_end) {
                uint64_t na = (uint64_t)change->to_index + (uint64_t)(a - change->index);
                st->anchor_row = (na < (uint64_t)st->row_count) ? (uint32_t)na : LNV_LIST_NO_INDEX;
            } else if (change->to_index > change->index && a >= src_end && a < change->to_index + change->count) {
                st->anchor_row = a - change->count;
            } else if (change->to_index < change->index && a >= change->to_index && a < change->index) {
                st->anchor_row = a + change->count;
            }
        }
    } else if (change->kind == LNV_LIST_CHANGE_REMOVE) {
        lnv_wtb_rows_shifted_(st, change->index);
        if (st->primary_selected != LNV_LIST_NO_INDEX) {
            uint64_t rem_end = (uint64_t)change->index + (uint64_t)change->count;
            if ((uint64_t)st->primary_selected >= rem_end) {
                st->primary_selected -= change->count;
            } else if (st->primary_selected >= change->index) {
                st->primary_selected = (st->row_count > 0u)
                    ? (change->index < st->row_count ? change->index : (st->row_count - 1u))
                    : LNV_LIST_NO_INDEX;
                st->single_on_release = false; /* the row that was pressed */
            }
            if (st->primary_selected >= st->row_count) {
                st->primary_selected = (st->row_count > 0u) ? (st->row_count - 1u) : LNV_LIST_NO_INDEX;
            }
            lnv_wtb_ask_primary_key_(st);
        }
        if (st->anchor_row != LNV_LIST_NO_INDEX) {
            uint64_t rem_end = (uint64_t)change->index + (uint64_t)change->count;
            if ((uint64_t)st->anchor_row >= rem_end) st->anchor_row -= change->count;
            else if (st->anchor_row >= change->index) {
                st->anchor_row = (st->row_count > 0u)
                    ? (change->index < st->row_count ? change->index : (st->row_count - 1u))
                    : LNV_LIST_NO_INDEX;
            }
        }
    }
    if (st->self_ui->drag != NULL) st->self_ui->drag->hooks->rows_changed(st->self_ui, st->self_node, change);
    n = lnv_ui_get_node_(st->self_ui, st->self_node);
    if (n != NULL) {
        lnv_ui_mark_node_dirty_(st->self_ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    }
}

static void lnv_wtb_on_model_changed_(void *user, const LnvListChange *change)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)user;
    LnvUi *ui = st != NULL ? st->self_ui : NULL;
    if (ui == NULL || lnv_ui_begin_call_(ui) != LNV_OK) return;
    st->taking_in++;
    lnv_wtb_model_changed_(st, change);
    st->taking_in--;
    (void)lnv_ui_end_call_(ui, LNV_OK);
}

static float lnv_wtb_total_col_width_(const LnvUiTableViewState_ *st);

/* The x at which the first column starts, from the leading edge of a table `w` wide. The vertical scrollbar is always
 * on the right, so a right-to-left table begins beside it. */
static float lnv_wtb_first_col_x_(const LnvUi *ui, const LnvUiNode_ *n, float w, float scroll_x)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)n->widget_state;
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    if (n->layout_cache.direction != 2u) return ins.left - scroll_x;
    return w - ins.right - (st->sb_v_visible ? st->bar_space : 0.0f) + scroll_x;
}

/* `out_vp_w`, `out_vp_h`: the view beside the bars, with the parts of it that contentInsets cover. The bars are between
 * the insets, and the upper one of those is below the header. */
static void lnv_wtb_sb_layout_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiTableViewState_ *st,
                               LnvRect bounds, bool *out_v_vis, bool *out_h_vis,
                               LnvRect *out_v_content, LnvRect *out_h_content,
                               double *out_total_w, double *out_total_h,
                               double *out_vp_w, double *out_vp_h)
{
    float space = st->bar_space;
    float row_h = fmaxf(8.0f, lnv_wtb_float_prop_(ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    float hdr_h = lnv_wtb_show_header_(ui, n)
                      ? fmaxf(12.0f, lnv_wtb_float_prop_(ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                      : 0.0f;
    double total_h = (double)st->row_count * (double)row_h;
    double total_w = (double)lnv_wtb_total_col_width_(st);
    double body_h = (double)fmaxf(0.0f, bounds.h - hdr_h);
    double vw = (double)fmaxf(0.0f, bounds.w);
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    double ins_w = (double)ins.left + (double)ins.right, ins_h = (double)ins.top + (double)ins.bottom;
    bool v_vis = lnv_uisb_wanted_(ui, n, lnv_uiscroll_max_(total_h, ins_h, body_h) > 0.5);
    bool h_vis = lnv_uisb_wanted_(ui, n, lnv_uiscroll_max_(total_w, ins_w, vw - (double)(v_vis ? space : 0.0f)) > 0.5);
    if (h_vis && !v_vis) v_vis = lnv_uisb_wanted_(ui, n, lnv_uiscroll_max_(total_h, ins_h, body_h - (double)space) > 0.5);
    if (out_v_vis != NULL) *out_v_vis = v_vis;
    if (out_h_vis != NULL) *out_h_vis = h_vis;
    if (out_vp_w != NULL) *out_vp_w = fmax(0.0, vw - (v_vis ? st->bar_space : 0.0));
    if (out_vp_h != NULL) *out_vp_h = fmax(0.0, body_h - (h_vis ? st->bar_space : 0.0));
    if (out_v_content != NULL) {
        *out_v_content = lnv_rect(bounds.x + 1.0f, bounds.y + hdr_h, fmaxf(0.0f, bounds.w - 2.0f),
                                  fmaxf(0.0f, (float)body_h - 1.0f - (h_vis ? st->bar_space : 0.0f)));
        *out_v_content = lnv_uiscroll_inside_(*out_v_content, ins);
    }
    if (out_h_content != NULL) {
        *out_h_content = lnv_rect(bounds.x + 1.0f, bounds.y + hdr_h,
                                  fmaxf(0.0f, bounds.w - 2.0f - (v_vis ? st->bar_space : 0.0f)),
                                  fmaxf(0.0f, (float)body_h - 1.0f));
        *out_h_content = lnv_uiscroll_inside_(*out_h_content, ins);
    }
    if (out_total_w != NULL) *out_total_w = total_w;
    if (out_total_h != NULL) *out_total_h = total_h;
}

static LnvRect lnv_wtb_local_cr_(const LnvUiNode_ *n)
{
    return lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
}

/* Returns the largest offset. `out_avail`: how much of the cells can be seen beside insets and bars; `out_total`: of how
 * much. */
static void lnv_wtb_extents_d_(const LnvUi *ui, const LnvUiNode_ *n, double out_max[2],
                               double *out_avail, double *out_total)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)n->widget_state;
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    double total_w = 0.0, total_h = 0.0, vp_w = 0.0, vp_h = 0.0;
    lnv_wtb_sb_layout_(ui, n, st, st->laid_out ? lnv_rect(0.0f, 0.0f, st->content_size.x, st->content_size.y) : lnv_wtb_local_cr_(n),
                       NULL, NULL, NULL, NULL, &total_w, &total_h, &vp_w, &vp_h);
    if (vp_h <= 0.0 && st->last_body_h > 0.0f) vp_h = (double)st->last_body_h;
    if (out_avail != NULL) {
        out_avail[0] = fmax(0.0, vp_w - (double)ins.left - (double)ins.right);
        out_avail[1] = fmax(0.0, vp_h - (double)ins.top - (double)ins.bottom);
    }
    if (out_total != NULL) {
        out_total[0] = total_w;
        out_total[1] = total_h;
    }
    out_max[0] = lnv_uiscroll_max_(total_w, (double)ins.left + (double)ins.right, vp_w);
    out_max[1] = lnv_uiscroll_max_(total_h, (double)ins.top + (double)ins.bottom, vp_h);
}

static void lnv_wtb_max_scroll_d_(const LnvUi *ui, const LnvUiNode_ *n, double out_max[2])
{
    lnv_wtb_extents_d_(ui, n, out_max, NULL, NULL);
}

/* What contentInsets leave of the height below the header. */
static float lnv_wtb_avail_h_(const LnvUi *ui, const LnvUiNode_ *n, float body_h)
{
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    return fmaxf(0.0f, body_h - ins.top - ins.bottom);
}

static void lnv_wtb_set_scroll_(LnvUi *ui, LnvNode table_view, const LnvUiNode_ *n, double next_x, double next_y)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)n->widget_state;
    double cur_x = 0.0, cur_y = 0.0, max[2];
    LnvScrollEventArgs sa;
    lnv_wtb_scroll_d_(ui, n, &cur_x, &cur_y);
    lnv_wtb_max_scroll_d_(ui, n, max);
    lnv_uiscroll_moved_(ui, table_view);
    if (!isfinite(next_x)) next_x = cur_x;
    if (!isfinite(next_y)) next_y = cur_y;
    if (next_x < 0.0) next_x = 0.0;
    if (next_x > max[0]) next_x = max[0];
    if (next_y < 0.0) next_y = 0.0;
    if (next_y > max[1]) next_y = max[1];
    if (fabs(next_x - cur_x) <= 1e-4 && fabs(next_y - cur_y) <= 1e-4) return;
    st->scroll_x_d = next_x;
    st->scroll_y_d = next_y;
    if (!lnv_wtb_write_scroll_prop_(ui, table_view, st, lnv_vec2((float)next_x, (float)next_y))) {
        n = lnv_ui_get_node_(ui, table_view);
        if (n != NULL && n->widget_state != NULL) {
            st = (LnvUiTableViewState_ *)n->widget_state;
            st->scroll_x_d = cur_x;
            st->scroll_y_d = cur_y;
        }
        return;
    }
    n = lnv_ui_get_node_(ui, table_view);
    if (n == NULL || n->widget_state == NULL) return;
    st = (LnvUiTableViewState_ *)n->widget_state;
    sa.offset = lnv_vec2((float)st->scroll_x_d, (float)st->scroll_y_d);
    sa.delta = lnv_vec2((float)(st->scroll_x_d - cur_x), (float)(st->scroll_y_d - cur_y));
    lnv_ui_mark_node_dirty_handle_(ui, table_view, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    (void)lnv_uiev_dispatch_ext_(ui, table_view, LNV_UI_EVENT_SCROLL, LNV_ROUTING_BUBBLE, &sa);
}

static void lnv_wtb_scroll_range_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollRange_ *io_range)
{
    double cur_x = 0.0, cur_y = 0.0, max[2];
    lnv_wtb_scroll_d_(ui, n, &cur_x, &cur_y);
    lnv_wtb_max_scroll_d_(ui, n, max);
    if (cur_x > max[0]) cur_x = max[0];
    if (cur_y > max[1]) cur_y = max[1];
    io_range->back[0] = cur_x;
    io_range->back[1] = cur_y;
    io_range->forward[0] = max[0] - cur_x;
    io_range->forward[1] = max[1] - cur_y;
    io_range->from_right = n->layout_cache.direction == 2u;
}

static void lnv_wtb_scroll_by_(LnvUi *ui, LnvNode table_view, const double *delta)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, table_view);
    double cur_x = 0.0, cur_y = 0.0, max[2];
    if (n == NULL) return;
    lnv_wtb_scroll_d_(ui, n, &cur_x, &cur_y);
    lnv_wtb_max_scroll_d_(ui, n, max);
    lnv_wtb_set_scroll_(ui, table_view, n, fmin(cur_x, max[0]) + delta[0], fmin(cur_y, max[1]) + delta[1]);
}

static void lnv_wtb_ensure_row_visible_(LnvUi *ui, LnvNode table_view, LnvUiTableViewState_ *st,
                                        const LnvUiNode_ *n, uint32_t row_idx)
{
    float row_h = fmaxf(8.0f, lnv_wtb_float_prop_(ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    float hdr_h = lnv_wtb_show_header_(ui, n)
                      ? fmaxf(12.0f, lnv_wtb_float_prop_(ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                      : 0.0f;
    float body_h = (st->last_body_h > 0.0f) ? st->last_body_h : fmaxf(0.0f, lnv_wtb_local_cr_(n).h - hdr_h);
    double cur_x = 0.0, cur_y = 0.0;
    double top = (double)row_idx * (double)row_h;
    double bot = top + (double)row_h;
    if (body_h <= 0.0f) return;
    lnv_wtb_scroll_d_(ui, n, &cur_x, &cur_y);
    lnv_wtb_set_scroll_(ui, table_view, n, cur_x,
                        lnv_uiscroll_nearest_(cur_y, top, bot, (double)lnv_wtb_avail_h_(ui, n, body_h)));
}

static void lnv_wtb_ensure_col_visible_(LnvUi *ui, LnvNode table_view, const LnvUiTableViewState_ *st,
                                        const LnvUiNode_ *n, uint32_t col_idx)
{
    float total_w = 0.0f, col_left = 0.0f, col_w = 0.0f;
    float vw = lnv_wtb_local_cr_(n).w - (st->sb_v_visible ? st->bar_space : 0.0f);
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    double cur_x = 0.0, cur_y = 0.0;
    uint32_t i;
    if (col_idx >= st->col_count || st->columns[col_idx].desc.hidden || vw <= 0.0f) return;
    for (i = 0u; i < st->col_count; ++i) {
        float w = st->columns[i].desc.hidden ? 0.0f : fmaxf(8.0f, st->columns[i].desc.width_dip);
        if (i == col_idx) {
            col_left = total_w;
            col_w = w;
        }
        total_w += w;
    }
    lnv_wtb_scroll_d_(ui, n, &cur_x, &cur_y);
    if (!isfinite(cur_x) || cur_x < 0.0) cur_x = 0.0;
    vw = fmaxf(0.0f, vw - ins.left - ins.right);
    lnv_wtb_set_scroll_(ui, table_view, n,
                        lnv_uiscroll_nearest_(cur_x, (double)col_left, (double)(col_left + col_w), (double)vw),
                        cur_y);
}

static void lnv_wtb_emit_selection_change_(LnvUi *ui, LnvNode table_view, const LnvUiTableViewState_ *st)
{
    LnvListSelectionEventArgs args;
    args.primary_index = st->primary_selected;
    args.selected_count = (uint32_t)lnv_hashmap_u64_count(&st->selected_keys);
    (void)lnv_uiev_dispatch_ext_(ui, table_view, LNV_UI_EVENT_SELECTION_CHANGE, LNV_ROUTING_BUBBLE, &args);
}

static LnvResult lnv_wtb_select_range_(LnvUi *ui, LnvNode table_view, LnvUiTableViewState_ *st,
                                       uint32_t from_row, uint32_t to_row, uint32_t primary_row)
{
    uint32_t lo = from_row < to_row ? from_row : to_row;
    uint32_t hi = from_row > to_row ? from_row : to_row;
    const LnvListModel *model = st->model;
    uint64_t primary_key = 0ull;
    uint32_t r;
    LnvHashMapU64 next;
    LnvResult res;
    if (hi >= st->row_count) return LNV_ERR_INVALID_ARGUMENT;
    st->single_on_release = false;
    lnv_hashmap_u64_init(&next, ui->alloc);
    res = lnv_hashmap_u64_reserve(&next, (size_t)(hi - lo) + 1u);
    if (res != LNV_OK) {
        lnv_hashmap_u64_destroy(&next);
        return res;
    }
    for (r = lo; r <= hi; ++r) {
        const uint64_t key = lnv_wtb_row_key_(model, r);
        if (st->model != model) { /* the application has set another one in there: that has no selection */
            lnv_hashmap_u64_destroy(&next);
            return LNV_OK;
        }
        if (r == primary_row) primary_key = key;
        res = lnv_hashmap_u64_set(&next, key, r == primary_row ? 2ull : 1ull);
        if (res != LNV_OK) {
            lnv_hashmap_u64_destroy(&next);
            return res;
        }
    }
    lnv_hashmap_u64_destroy(&st->selected_keys);
    st->selected_keys = next;
    st->primary_selected = primary_row;
    st->primary_key = primary_key;
    lnv_wtb_emit_selection_change_(ui, table_view, st);
    lnv_ui_mark_node_dirty_handle_(ui, table_view, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

static LnvResult lnv_wtb_toggle_row_(LnvUi *ui, LnvNode table_view, LnvUiTableViewState_ *st, uint32_t row_idx)
{
    const LnvListModel *model = st->model;
    uint64_t key, dummy = 0ull;
    if (row_idx >= st->row_count) return LNV_ERR_INVALID_ARGUMENT;
    st->single_on_release = false; /* a row that is held as well: what the keys select counts */
    key = lnv_wtb_row_key_(model, row_idx);
    if (st->model != model) return LNV_OK; /* as above */
    if (lnv_hashmap_u64_get(&st->selected_keys, key, &dummy)) {
        (void)lnv_hashmap_u64_remove(&st->selected_keys, key, &dummy);
        if (st->primary_key == key) {
            size_t cur = 0u;
            uint64_t k = 0ull, v = 0ull;
            if (lnv_hashmap_u64_next(&st->selected_keys, &cur, &k, &v)) {
                (void)lnv_hashmap_u64_set(&st->selected_keys, k, 2ull);
                st->primary_key = k;
                if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->index_of_key != NULL) {
                    st->primary_selected = st->model->vtbl->index_of_key(st->model, k);
                } else {
                    st->primary_selected = (k > 0ull && k <= (uint64_t)st->row_count) ? (uint32_t)(k - 1ull) : LNV_LIST_NO_INDEX;
                }
            } else {
                st->primary_selected = LNV_LIST_NO_INDEX;
                st->primary_key = 0ull;
            }
        }
    } else {
        if (st->primary_key != 0ull && lnv_hashmap_u64_get(&st->selected_keys, st->primary_key, &dummy)) {
            (void)lnv_hashmap_u64_set(&st->selected_keys, st->primary_key, 1ull);
        }
        {
            LnvResult res = lnv_hashmap_u64_set(&st->selected_keys, key, 2ull);
            if (res != LNV_OK) return res;
        }
        st->primary_selected = row_idx;
        st->primary_key = key;
        st->anchor_row = row_idx;
    }
    lnv_wtb_emit_selection_change_(ui, table_view, st);
    lnv_ui_mark_node_dirty_handle_(ui, table_view, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

/* `row` has been pressed without a key. If it is selected with others, these stay until the button is up: the user may want to
 * drag them. false: it is not selected. */
static bool lnv_wtb_press_selected_(LnvUi *ui, LnvNode table_view, LnvUiTableViewState_ *st, uint32_t row)
{
    const LnvListModel *model = st->model;
    uint64_t key = lnv_wtb_row_key_(model, row), v = 0ull;
    if (st->model != model) return true; /* the application has set another one in there */
    if (!lnv_hashmap_u64_get(&st->selected_keys, key, &v)) return false;
    if (lnv_hashmap_u64_get(&st->selected_keys, st->primary_key, &v)) {
        (void)lnv_hashmap_u64_set(&st->selected_keys, st->primary_key, 1ull);
    }
    (void)lnv_hashmap_u64_set(&st->selected_keys, key, 2ull);
    st->primary_selected = row;
    st->primary_key = key;
    st->single_on_release = true;
    lnv_ui_mark_node_dirty_handle_(ui, table_view, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return true;
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wtb_init_(const LnvWidgetSelf *self)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)self->state;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->self_node = self->node;
    st->self_ui = self->ui;
    st->delegate = lnv_table_cell_delegate_default();
    st->primary_selected = LNV_LIST_NO_INDEX;
    st->anchor_row = LNV_LIST_NO_INDEX;
    st->hovered_row = -1;
    st->hovered_col = -1;
    lnv_hashmap_u64_init(&st->selected_keys, self->ui->alloc);
    lnv_strbuf_init(&st->row_name, self->ui->alloc);
    return LNV_OK;
}

static void lnv_wtb_fini_(const LnvWidgetSelf *self)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)self->state;
    if (st == NULL) return;
    lnv_wtb_close_col_menu_(self->ui, st, true);
    if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->unsubscribe != NULL &&
        st->model_token != 0ull) {
        st->model->vtbl->unsubscribe(st->model, st->model_token);
        st->model_token = 0ull;
    }
    /* Realized and pooled cell children were already reclaimed post-order by lnv_uitree_reclaim_rec_;
     * do not call delegate.unbind_cell with stale handles or re-enter user code during teardown (UI8). */
    if (st->pool != NULL) {
        lnv_free(self->ui->alloc, st->pool, (size_t)st->pool_cap * sizeof(LnvWtbCellSlot_), LNV_ALIGNOF(LnvWtbCellSlot_));
        st->pool = NULL;
        st->pool_count = 0u;
        st->pool_cap = 0u;
    }
    lnv_wtb_free_columns_(self->ui, st);
    lnv_hashmap_u64_destroy(&st->selected_keys);
    lnv_strbuf_destroy(&st->row_name);
}

static float lnv_wtb_total_col_width_(const LnvUiTableViewState_ *st)
{
    float total = 0.0f;
    uint32_t i;
    for (i = 0u; i < st->col_count; ++i) {
        if (!st->columns[i].desc.hidden) total += st->columns[i].desc.width_dip;
    }
    return total;
}

static LnvMeasureResult lnv_wtb_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    float row_h = lnv_wtb_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f);
    float hdr_h = lnv_wtb_show_header_(self->ui, n) ? lnv_wtb_float_prop_(self->ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f) : 0.0f;
    float nat_w = (st != NULL && st->col_count > 0u) ? lnv_wtb_total_col_width_(st) : 360.0f;
    float nat_h = hdr_h + (float)(st != NULL ? st->row_count : 0u) * row_h;
    LnvThickness ins = lnv_uiscroll_insets_(self->ui, n);
    LnvMeasureResult m;
    nat_w += ins.left + ins.right;
    nat_h += ins.top + ins.bottom;
    lnv_ui_icon_mark_needed_(self->ui, "chevron-up");
    lnv_ui_icon_mark_needed_(self->ui, "chevron-down");
    if (!isfinite(nat_h) || nat_h > 480.0f) nat_h = 480.0f;
    m.size.x = isfinite(c.max_width) ? c.max_width : nat_w;
    m.size.y = isfinite(c.max_height) ? c.max_height : nat_h;
    m.size.x = fmaxf(c.min_width, fminf(m.size.x, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(m.size.y, c.max_height));
    m.baseline = NAN;
    return m;
}

static void lnv_wtb_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    float row_h, hdr_h, body_y, body_h, lead_h;
    LnvVec2 scroll;
    uint32_t first_row, last_row, r, c, p;
    uint64_t ver0;
    bool focused;
    if (st == NULL || n == NULL) return;

    if (st->row_count == 0u || st->col_count == 0u || st->columns == NULL ||
        !st->has_delegate || st->delegate.create_cell == NULL) {
        (void)lnv_wtb_unbind_all_pool_(self->ui, st);
        return;
    }
    ver0 = st->struct_version;

    row_h = fmaxf(8.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    hdr_h = lnv_wtb_show_header_(self->ui, n)
                ? fmaxf(12.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                : 0.0f;
    body_y = content_rect.y + hdr_h;
    body_h = fmaxf(0.0f, content_rect.h - hdr_h);
    st->content_size = lnv_vec2(content_rect.w, content_rect.h);
    st->laid_out = true;
    st->bar_space = lnv_uisb_overlay_(self->ui, n, false) ? 0.0f : LNV_W_SCROLLBAR_THICKNESS;
    lnv_wtb_sb_layout_(self->ui, n, st, content_rect, &st->sb_v_visible, &st->sb_h_visible,
                       NULL, NULL, NULL, NULL, NULL, NULL);
    st->last_body_h = body_h - (st->sb_h_visible ? st->bar_space : 0.0f);
    if (st->last_body_h < 0.0f) st->last_body_h = 0.0f;
    double sx = 0.0, sy = 0.0;
    LnvVec2 over;
    lnv_wtb_scroll_d_(self->ui, n, &sx, &sy);
    {
        double max[2];
        lnv_wtb_max_scroll_d_(self->ui, n, max);
        if (sx > max[0] || sy > max[1]) { /* there is less to show than before */
            sx = fmin(sx, max[0]);
            sy = fmin(sy, max[1]);
            st->scroll_x_d = sx;
            st->scroll_y_d = sy;
            (void)lnv_wtb_write_scroll_prop_(self->ui, self->node, st, lnv_vec2((float)sx, (float)sy));
            n = lnv_ui_get_node_(self->ui, self->node);
            if (n == NULL || n->widget_state == NULL) return;
            st = (LnvUiTableViewState_ *)n->widget_state;
        }
    }

    lead_h = lnv_uiscroll_insets_(self->ui, n).top;
    lnv_wtb_row_range_(sy - (double)lead_h, body_h, row_h, st->row_count, &first_row, &last_row);
    over = lnv_uiscroll_over_(self->ui, self->node);
    sx += (double)over.x;
    sy += (double)over.y;
    scroll = lnv_vec2((float)sx, (float)sy);
    focused = (n->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u;
    if (st->bound_rtl != (n->layout_cache.direction == 2u)) {
        st->bound_rtl = !st->bound_rtl;
        st->needs_rebind_all = true;
    }

    /* Pass 1: mark active cells that remain visible in both row & column ranges, then recycle the
     * rest before acquiring new ones so scrolling reuses pooled cells with zero allocations (KI-319). */
    for (p = 0u; p < st->pool_count; ++p) st->pool[p].keep = false;
    {
        bool is_rtl0 = (n->layout_cache.direction == 2u);
        float col_x0 = content_rect.x + lnv_wtb_first_col_x_(self->ui, n, content_rect.w, scroll.x);
        for (c = 0u; c < st->col_count; ++c) {
            float cw, cx;
            if (st->columns[c].desc.hidden) continue;
            cw = st->columns[c].desc.width_dip;
            cx = is_rtl0 ? (col_x0 - cw) : col_x0;
            if (cx + cw >= content_rect.x && cx <= content_rect.x + content_rect.w) {
                uint32_t col_id = st->columns[c].desc.column_id;
                for (p = 0u; p < st->pool_count; ++p) {
                    if (st->pool[p].in_use && st->pool[p].column_id == col_id &&
                        st->pool[p].bound_row >= first_row && st->pool[p].bound_row < last_row) {
                        st->pool[p].keep = true;
                    }
                }
            }
            col_x0 = is_rtl0 ? (col_x0 - cw) : (col_x0 + cw);
        }
    }
    if (!lnv_wtb_unbind_slots_(self->ui, st, true)) return;
    n = lnv_ui_get_node_(self->ui, self->node);
    if (n == NULL || n->widget_state == NULL) return;
    st = (LnvUiTableViewState_ *)n->widget_state;
    if (st->struct_version != ver0 || st->columns == NULL) {
        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
        return;
    }

    for (r = first_row; r < last_row; ++r) {
        bool is_rtl;
        float col_x, row_y;
        uint64_t rk, dummy = 0ull;
        bool is_sel, is_primary;
        n = lnv_ui_get_node_(self->ui, self->node);
        if (n == NULL || n->widget_state == NULL) return;
        st = (LnvUiTableViewState_ *)n->widget_state;
        if (st->struct_version != ver0 || st->columns == NULL || r >= st->row_count) {
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            return;
        }
        is_rtl = (n->layout_cache.direction == 2u);
        col_x = content_rect.x + lnv_wtb_first_col_x_(self->ui, n, content_rect.w, scroll.x);
        row_y = body_y + lead_h + (float)((double)r * (double)row_h - sy);
        rk = lnv_wtb_row_key_(st->model, r);
        is_sel = lnv_hashmap_u64_get(&st->selected_keys, rk, &dummy);
        is_primary = (r == st->primary_selected);
        for (c = 0u; c < st->col_count; ++c) {
            float cw, cx;
            uint32_t col_id, align;
            int32_t sidx;
            bool need_bind = false, col_focused;
            LnvNode cell;
            if (st->columns[c].desc.hidden) continue;
            cw = st->columns[c].desc.width_dip;
            col_id = st->columns[c].desc.column_id;
            align = (uint32_t)st->columns[c].desc.align;
            cx = is_rtl ? (col_x - cw) : col_x;
            col_focused = (col_id == st->focused_col_id);
            if (cx + cw >= content_rect.x && cx <= content_rect.x + content_rect.w) {
                sidx = lnv_wtb_find_active_cell_(st, col_id, r);
                if (sidx < 0) {
                    sidx = lnv_wtb_acquire_cell_idx_(self->ui, st, col_id, r, ver0);
                    n = lnv_ui_get_node_(self->ui, self->node);
                    if (n == NULL || n->widget_state == NULL) return;
                    st = (LnvUiTableViewState_ *)n->widget_state;
                    if (st->struct_version != ver0 || st->columns == NULL || c >= st->col_count || r >= st->row_count) {
                        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
                        return;
                    }
                    need_bind = true;
                }
                if (sidx >= 0) {
                    LnvWtbCellSlot_ *slot = &st->pool[sidx];
                    LnvUiNode_ *cn;
                    cell = slot->node;
                    if (st->needs_rebind_all || !slot->bound_valid || slot->bound_dirty ||
                        slot->bound_row != r ||
                        slot->bound_key != rk ||
                        slot->bound_selected != is_sel ||
                        slot->bound_is_primary != is_primary ||
                        slot->bound_focused != focused ||
                        slot->bound_col_focused != col_focused) {
                        need_bind = true;
                    }
                    slot->bound_valid = true;
                    slot->bound_dirty = false;
                    slot->bound_row = r;
                    slot->bound_key = rk;
                    slot->bound_selected = is_sel;
                    slot->bound_is_primary = is_primary;
                    slot->bound_focused = focused;
                    slot->bound_col_focused = col_focused;

                    cn = lnv_ui_get_node_(self->ui, cell);
                    if (need_bind && cn != NULL && st->delegate.bind_cell != NULL) {
                        uint32_t saved_lay = self->ui->in_layout_depth;
                        self->ui->in_layout_depth = 0u;
                        st->delegate.bind_cell(self->ui, cell, st->model, r, col_id, st->delegate.user);
                        self->ui->in_layout_depth = saved_lay;
                        /* Re-validate widget liveness & structural version after bind_cell (KI-179). */
                        n = lnv_ui_get_node_(self->ui, self->node);
                        if (n == NULL || n->widget_state == NULL) return;
                        st = (LnvUiTableViewState_ *)n->widget_state;
                        if (st->struct_version != ver0 || st->columns == NULL || c >= st->col_count ||
                            r >= st->row_count) {
                            lnv_ui_mark_node_dirty_handle_(self->ui, self->node,
                                                            LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
                            return;
                        }
                    }
                    cn = lnv_ui_get_node_(self->ui, cell);
                    if (cn != NULL) {
                        lnv_uiev_set_managed_state_(self->ui, cn, LNV_STATE_DRAGGED, lnv_uiev_row_dragged_(self->ui, self->node, r));
                    }
                    (void)lnv_uistyle_reconcile_node_ext_(self->ui, cell);
                    cn = lnv_ui_get_node_(self->ui, cell);
                    if (cn != NULL) {
                        float cell_pad = fminf(8.0f, cw * 0.25f);
                        float inner_w = fmaxf(0.0f, cw - cell_pad * 2.0f);
                        LnvConstraints ic = {0.0f, inner_w, 0.0f, row_h};
                        LnvMeasureResult cm = lnv_uilay_measure_node_ext_(self->ui, cn, ic);
                        float ch = (cm.size.y > 0.0f && cm.size.y < row_h) ? cm.size.y : row_h;
                        float cy = row_y + floorf((row_h - ch) * 0.5f);
                        float cell_w = (cm.size.x > 0.0f && cm.size.x < inner_w) ? ceilf(cm.size.x) : inner_w;
                        float inner_x = cx + cell_pad;
                        if (align == LNV_TEXT_ALIGN_START || cell_w >= inner_w) {
                            cell_w = inner_w;
                        } else {
                            bool align_right =
                                (align == LNV_TEXT_ALIGN_RIGHT) ||
                                (!is_rtl && align == LNV_TEXT_ALIGN_END);
                            if (align == LNV_TEXT_ALIGN_CENTER) {
                                inner_x = cx + cell_pad + floorf((inner_w - cell_w) * 0.5f);
                            } else if (align_right) {
                                inner_x = cx + cw - cell_pad - cell_w;
                            }
                        }
                        cn = lnv_ui_get_node_(self->ui, cell);
                        if (cn != NULL) {
                            lnv_uilay_arrange_node_ext_(self->ui, cn, lnv_rect(inner_x, cy, cell_w, ch),
                                                        lnv_vec2(inner_w, row_h));
                        }
                        n = lnv_ui_get_node_(self->ui, self->node);
                        if (n == NULL || n->widget_state == NULL) return;
                        st = (LnvUiTableViewState_ *)n->widget_state;
                        if (st->struct_version != ver0 || st->columns == NULL || c >= st->col_count ||
                            r >= st->row_count) {
                            lnv_ui_mark_node_dirty_handle_(self->ui, self->node,
                                                            LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
                            return;
                        }
                    }
                }
            }
            col_x = is_rtl ? (col_x - cw) : (col_x + cw);
        }
    }
    st->needs_rebind_all = false;
}

static void lnv_wtb_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)self->state;
    LnvColor8 bg, hdr_bg, border_c, border_strong_c, accent_c, hover_c, text_c;
    LnvCornerRadii rad;
    LnvPaint p_bg, p_hdr, p_border, p_border_strong, p_hover, p_accent;
    float hdr_h;
    bool is_rtl, focused, focus_visible;
    uint32_t c;
    if (st == NULL || n == NULL) return;

    bg = lnv_w_theme_color_(ui, n, "color.surface", lnv_color8(0xFAu, 0xFBu, 0xFCu, 0xFFu));
    rad = lnv_w_theme_radii_(ui, n, "radius.sm", 5.0f);
    p_bg = lnv_paint_solid(bg);
    lnv_canvas_fill_rounded_rect(canvas, bounds, rad, &p_bg);

    hdr_h = lnv_wtb_show_header_(ui, n)
                ? fmaxf(12.0f, lnv_wtb_float_prop_(ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                : 0.0f;
    if (hdr_h <= 0.0f) return;

    hdr_bg = lnv_w_theme_color_(ui, n, "color.surfaceSubtle", lnv_color8(0xECu, 0xEFu, 0xF4u, 0xFFu));
    border_c = lnv_w_theme_color_(ui, n, "color.border", lnv_color8(0xD8u, 0xDEu, 0xE8u, 0xFFu));
    border_strong_c = lnv_w_theme_color_(ui, n, "color.borderStrong", border_c);
    accent_c = lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
    hover_c = lnv_w_theme_color_(ui, n, "color.list.hover",
                                 lnv_color8(accent_c.r, accent_c.g, accent_c.b, 20u));
    text_c = lnv_w_effective_fg_(ui, n);
    is_rtl = (n->layout_cache.direction == 2u);
    focused = (n->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u;
    focus_visible = (n->states & LNV_STATE_FOCUS_VISIBLE) != 0u;

    p_hdr = lnv_paint_solid(hdr_bg);
    p_border = lnv_paint_solid(lnv_w_color_with_alpha_(border_c, 0.65f));
    p_border_strong = lnv_paint_solid(border_strong_c);
    p_hover = lnv_paint_solid(hover_c);
    p_accent = lnv_paint_solid(accent_c);

    /* Draw sticky header row outside the content fade layer so it stays crisp above scrolled data rows. */
    {
        LnvRect cr = lnv_w_content_rect_(n, bounds);
        float rx0 = fmaxf(cr.x, bounds.x + 1.0f);
        float rx1 = fminf(cr.x + cr.w, bounds.x + bounds.w - 1.0f);
        float hy0 = fmaxf(cr.y, bounds.y + 1.0f);
        float hy1 = fminf(cr.y + hdr_h, cr.y + cr.h);
        double sx = 0.0;
        LnvVec2 over = lnv_uiscroll_over_(ui, n->self_handle);
        float col_x;
        LnvRect hr = lnv_rect(rx0, hy0, fmaxf(0.0f, rx1 - rx0), fmaxf(0.0f, hy1 - hy0));
        lnv_wtb_scroll_d_(ui, n, &sx, NULL);
        col_x = cr.x + lnv_wtb_first_col_x_(ui, n, cr.w, (float)(sx + (double)over.x));
        lnv_uidraw_push_clip_rect_(ui, canvas, hr);
        lnv_canvas_fill_rect(canvas, hr, &p_hdr);
        for (c = 0u; c < st->col_count; ++c) {
            float cw, cx, cell_pad;
            bool is_sorted;
            if (st->columns[c].desc.hidden) continue;
            cw = st->columns[c].desc.width_dip;
            cx = is_rtl ? (col_x - cw) : col_x;
            cell_pad = fminf(8.0f, cw * 0.25f);
            is_sorted = (st->sort_dir != LNV_SORT_NONE && st->sort_col_id == st->columns[c].desc.column_id);

            if (is_sorted) {
                LnvPaint sort_bg = lnv_paint_solid(lnv_color8(accent_c.r, accent_c.g, accent_c.b, 20u));
                lnv_canvas_fill_rect(canvas, lnv_rect(cx, hy0, cw, fmaxf(0.0f, hy1 - 1.0f - hy0)), &sort_bg);
            } else if ((int32_t)c == st->hovered_col) {
                lnv_canvas_fill_rect(canvas, lnv_rect(cx, hy0, cw, fmaxf(0.0f, hy1 - 1.0f - hy0)), &p_hover);
            }
            if (focused && focus_visible && st->columns[c].desc.column_id == st->focused_col_id) {
                lnv_canvas_fill_rect(canvas, lnv_rect(cx + 1.0f, cr.y + hdr_h - 3.0f, fmaxf(0.0f, cw - 2.0f), 2.0f),
                                     &p_accent);
            }
            if (st->hdr_dragging && st->hdr_drag_moved && c == st->hdr_drag_target_idx) {
                float drop_x = is_rtl ? (cx + cw - 2.0f) : cx;
                lnv_canvas_fill_rect(canvas, lnv_rect(drop_x, hy0, 2.0f, fmaxf(0.0f, hy1 - 1.0f - hy0)),
                                     &p_accent);
            }

            if (st->columns[c].title_copy != NULL && st->columns[c].title_len > 0u) {
                LnvUiTextParams_ tp;
                float arrow_reserve = is_sorted ? 16.0f : 0.0f;
                float avail_w = fmaxf(4.0f, cw - cell_pad * 2.0f - arrow_reserve);
                float tx = is_rtl ? (cx + cell_pad + arrow_reserve) : (cx + cell_pad);
                uint32_t col_align = (uint32_t)st->columns[c].desc.align;
                uint8_t ui_align = 0u; /* START */
                if (col_align == LNV_TEXT_ALIGN_CENTER) {
                    ui_align = 1u;
                } else if (col_align == LNV_TEXT_ALIGN_END ||
                           (!is_rtl && col_align == LNV_TEXT_ALIGN_RIGHT) ||
                           (is_rtl && col_align == LNV_TEXT_ALIGN_LEFT)) {
                    ui_align = 2u;
                }
                memset(&tp, 0, sizeof(tp));
                tp.text = st->columns[c].title_copy;
                tp.text_len = st->columns[c].title_len;
                tp.max_width = avail_w;
                tp.max_lines = 1u;
                tp.align = ui_align;
                tp.overflow = 1u;
                (void)lnv_w_text_cache_measure_(ui, n, &st->columns[c].title_tc, &tp);
                lnv_w_text_cache_draw_(
                    ui, canvas, &st->columns[c].title_tc,
                    lnv_vec2(tx, cr.y + fmaxf(0.0f, (hdr_h - st->columns[c].title_tc.measured_h) * 0.5f)),
                    lnv_rect(cx + cell_pad, cr.y, fmaxf(0.0f, cw - cell_pad * 2.0f), hdr_h), true,
                    is_sorted ? accent_c : text_c);
            }
            if (is_sorted) {
                float ix = is_rtl ? (cx + cell_pad) : (cx + cw - cell_pad - 10.0f);
                LnvRect ibox = lnv_rect(ix, cr.y + (hdr_h - 10.0f) * 0.5f, 10.0f, 10.0f);
                lnv_ui_icon_draw_(ui, canvas, (st->sort_dir == LNV_SORT_ASC) ? "chevron-up" : "chevron-down",
                                 ibox, accent_c);
            }
            {
                float sep_x = is_rtl ? cx : (cx + cw - 1.0f);
                lnv_canvas_fill_rect(canvas, lnv_w_snap_vrule_(sep_x, cr.y + 5.0f, 1.0f,
                                                               fmaxf(0.0f, hdr_h - 10.0f),
                                                               lnv_ui_effective_content_scale_(ui, n->self_handle)),
                                     &p_border);
            }
            col_x = is_rtl ? (col_x - cw) : (col_x + cw);
        }
        lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(rx0, cr.y + hdr_h - 1.0f,
                                                       fmaxf(0.0f, rx1 - rx0), 1.0f,
                                                       lnv_ui_effective_content_scale_(ui, n->self_handle)),
                             &p_border_strong);
        lnv_canvas_pop(canvas);
    }
}

static void lnv_wtb_draw_more_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds, bool over)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)n->widget_state;
    LnvColor8 hdr_bg, border_c, accent_c, sel_c, hover_c, stripe_c;
    LnvPaint p_border, p_sel, p_hover, p_stripe, p_accent;
    LnvRect cr;
    LnvThickness ins;
    float row_h, hdr_h, body_y, body_h, rx0, rx1;
    double sy = 0.0;
    uint32_t first_row, last_row, r;
    bool is_rtl, focused, focus_visible, drew_row_focus = false;
    if (st == NULL) return;
    if (over) {
        lnv_w_draw_border_and_focus_(ui, n, canvas, bounds, &st->last_focus_ring_mode);
        return;
    }

    hdr_bg = lnv_w_theme_color_(ui, n, "color.surfaceSubtle", lnv_color8(0xECu, 0xEFu, 0xF4u, 0xFFu));
    border_c = lnv_w_theme_color_(ui, n, "color.border", lnv_color8(0xD8u, 0xDEu, 0xE8u, 0xFFu));
    accent_c = lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
    sel_c = lnv_w_theme_color_(ui, n, "color.list.selected",
                               lnv_color8(accent_c.r, accent_c.g, accent_c.b, 48u));
    hover_c = lnv_w_theme_color_(ui, n, "color.list.hover",
                                 lnv_color8(accent_c.r, accent_c.g, accent_c.b, 20u));
    stripe_c = lnv_w_color_with_alpha_(hdr_bg, 0.48f);
    is_rtl = (n->layout_cache.direction == 2u);
    focused = (n->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u;
    focus_visible = (n->states & LNV_STATE_FOCUS_VISIBLE) != 0u;

    p_border = lnv_paint_solid(lnv_w_color_with_alpha_(border_c, 0.65f));
    p_sel = lnv_paint_solid(sel_c);
    p_hover = lnv_paint_solid(hover_c);
    p_stripe = lnv_paint_solid(stripe_c);
    p_accent = lnv_paint_solid(accent_c);

    cr = lnv_w_content_rect_(n, bounds);
    rx0 = fmaxf(cr.x, bounds.x + 1.0f);
    rx1 = fminf(cr.x + cr.w, bounds.x + bounds.w - 1.0f);
    row_h = fmaxf(8.0f, lnv_wtb_float_prop_(ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    hdr_h = lnv_wtb_show_header_(ui, n)
                ? fmaxf(12.0f, lnv_wtb_float_prop_(ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                : 0.0f;
    body_y = cr.y + hdr_h;
    body_h = fmaxf(0.0f, cr.h - hdr_h);
    lnv_wtb_scroll_d_(ui, n, NULL, &sy);
    ins = lnv_uiscroll_insets_(ui, n);

    lnv_wtb_row_range_(sy - (double)ins.top, body_h, row_h, st->row_count, &first_row, &last_row);
    sy += (double)lnv_uiscroll_over_(ui, n->self_handle).y;

    /* Draw visible row backgrounds + subtle dark/light zebra + hover + selection + grid lines. */
    for (r = first_row; r < last_row; ++r) {
        float ry = body_y + ins.top + (float)((double)r * (double)row_h - sy);
        LnvRect rr = lnv_rect(rx0, ry, fmaxf(0.0f, rx1 - rx0), row_h);
        /* The cells move sideways under the insets as well, and the row is behind all of them. Its marks are where
         * they can be seen. */
        float mark_x = rr.x + ins.left, mark_w = fmaxf(0.0f, rr.w - ins.left - ins.right);
        uint64_t rk = lnv_wtb_row_key_(st->model, r);
        uint64_t dummy = 0ull;
        bool is_sel = lnv_hashmap_u64_get(&st->selected_keys, rk, &dummy);
        if (is_sel) {
            lnv_canvas_fill_rect(canvas, rr, &p_sel);
            if (r == st->primary_selected) {
                float bar_x = is_rtl ? (mark_x + mark_w - 2.5f) : mark_x;
                lnv_canvas_fill_rect(canvas, lnv_rect(bar_x, ry + 2.0f, 2.5f, fmaxf(0.0f, row_h - 4.0f)), &p_accent);
                if (focused && focus_visible) {
                    lnv_w_draw_row_focus_ring_(ui, n, canvas,
                                               lnv_rect(mark_x + 0.5f, ry + 0.5f, fmaxf(0.0f, mark_w - 1.0f),
                                                        fmaxf(0.0f, row_h - 1.5f)),
                                               lnv_corner_radii(2.0f));
                    drew_row_focus = true;
                }
            }
        } else if ((int32_t)r == st->hovered_row) {
            lnv_canvas_fill_rect(canvas, rr, &p_hover);
        } else if ((r & 1u) != 0u) {
            lnv_canvas_fill_rect(canvas, rr, &p_stripe);
        }
        lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(rx0, ry + row_h - 1.0f,
                                                       fmaxf(0.0f, rx1 - rx0), 1.0f,
                                                       lnv_ui_effective_content_scale_(ui, n->self_handle)),
                             &p_border);
    }
    st->last_focus_ring_mode = drew_row_focus ? 1u : 0u;
}

/* Rows scroll under the header, not over it, and a scrollbar is not a part of the cells below it. */
static bool lnv_wtb_child_area_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect *out_area)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)n->widget_state;
    LnvRect cr = lnv_wtb_local_cr_(n);
    float h = lnv_wtb_show_header_(ui, n)
                  ? fmaxf(12.0f, lnv_wtb_float_prop_(ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                  : 0.0f;
    float w = cr.w, below = cr.h - h;
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    if (st == NULL) return false;
    if (st->sb_v_visible && ins.right <= 0.0f) w -= st->bar_space; /* else there are cells on both sides of it */
    if (st->sb_h_visible && ins.bottom <= 0.0f) below -= st->bar_space;
    *out_area = lnv_rect(cr.x, cr.y + h, fmaxf(0.0f, w), fmaxf(0.0f, below));
    return true;
}

static void lnv_wtb_scroll_bars_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollBars_ *out)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)n->widget_state;
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    lnv_wtb_sb_layout_(ui, n, st, lnv_wtb_local_cr_(n), &out->shown[1],
                       &out->shown[0], &out->area[1], &out->area[0], NULL, NULL, &out->view[0], &out->view[1]);
    out->view[0] = fmax(0.0, out->view[0] - (double)ins.left - (double)ins.right);
    out->view[1] = fmax(0.0, out->view[1] - (double)ins.top - (double)ins.bottom);
    out->from_end[0] = n->layout_cache.direction == 2u;
    out->overlay = st->bar_space == 0.0f;
    out->outline = lnv_w_theme_radii_(ui, n, "radius.sm", 5.0f);
}

uint8_t lnv_wtb_last_focus_ring_mode_for_test_(const LnvUi *ui, LnvNode node)
{
    LnvUiTableViewState_ *st = NULL;
    if (lnv_wtb_resolve_(ui, node, &st, NULL) != LNV_OK || st == NULL) return 0u;
    return st->last_focus_ring_mode;
}

static void lnv_wtb_col_menu_item_cb_(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LnvWtbColMenuCtx_ *ctx = (LnvWtbColMenuCtx_ *)user;
    LnvUiTableViewState_ *st = NULL;
    LnvNode tv, pop;
    uint32_t col_id;
    int32_t idx;
    LNV_UNUSED(event);
    if (ctx == NULL || ui == NULL) return;
    tv = ctx->table_view;
    pop = ctx->popup;
    col_id = ctx->column_id;
    lnv_ui_close_popup(ui, pop);
    if (lnv_wtb_resolve_(ui, tv, &st, NULL) != LNV_OK) return;
    idx = lnv_wtb_find_col_idx_(st, col_id);
    if (idx < 0) return;
    if (!st->columns[idx].desc.hidden && lnv_wtb_visible_col_count_(st) <= 1u) return;
    st->columns[idx].desc.hidden = !st->columns[idx].desc.hidden;
    (void)lnv_wtb_ensure_focused_col_(st);
    st->struct_version++;
    lnv_wtb_emit_col_state_change_(ui, tv);
}

static void lnv_wtb_open_col_menu_(LnvUi *ui, LnvNode table_view, LnvUiTableViewState_ *st, LnvVec2 pointer_pos)
{
    bool use_menu;
    LnvNode root = {0u}, list_host = {0u};
    LnvPopupDesc pd;
    LnvWtbColMenuCtx_ *ctxs = NULL;
    uint32_t i, vis_cnt;
    LnvResult r;
    if (st->col_count == 0u) return;
    lnv_wtb_close_col_menu_(ui, st, true);

    use_menu = lnv_uireg_class_by_id_(ui, LNV_WIDGET_MENU) != NULL &&
               lnv_uireg_class_by_id_(ui, LNV_WIDGET_MENU_ITEM) != NULL;
    if (use_menu) {
        r = lnv_node_create(ui, LNV_WIDGET_MENU, &root);
        if (r != LNV_OK) return;
        list_host = root;
    } else {
        if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_PANEL) == NULL ||
            lnv_uireg_class_by_id_(ui, LNV_WIDGET_COLUMN) == NULL ||
            lnv_uireg_class_by_id_(ui, LNV_WIDGET_BUTTON) == NULL) {
            return;
        }
        if (lnv_node_create(ui, LNV_WIDGET_PANEL, &root) != LNV_OK) return;
        if (lnv_node_create(ui, LNV_WIDGET_COLUMN, &list_host) != LNV_OK ||
            lnv_node_append(ui, root, list_host) != LNV_OK) {
            lnv_node_destroy(ui, root);
            return;
        }
    }

    ctxs = (LnvWtbColMenuCtx_ *)lnv_alloc(ui->alloc, (size_t)st->col_count * sizeof(LnvWtbColMenuCtx_),
                                          LNV_ALIGNOF(LnvWtbColMenuCtx_));
    if (ctxs == NULL) {
        lnv_node_destroy(ui, root);
        return;
    }
    vis_cnt = lnv_wtb_visible_col_count_(st);
    for (i = 0u; i < st->col_count; ++i) {
        LnvNode item = {0u};
        LnvWidgetClassId wid = use_menu ? LNV_WIDGET_MENU_ITEM : LNV_WIDGET_BUTTON;
        char label[1088];
        const char *title = (st->columns[i].title_copy != NULL && st->columns[i].title_len > 0u)
                                ? st->columns[i].title_copy
                                : "Column";
        bool can_toggle = st->columns[i].desc.hidden || (vis_cnt > 1u);
        size_t at = (size_t)snprintf(label, sizeof(label), "%s ", st->columns[i].desc.hidden ? "[ ]" : "[x]");
        if (use_menu) (void)lnv_w_escape_mnemonic_(title, strlen(title), label + at, sizeof(label) - at);
        else (void)snprintf(label + at, sizeof(label) - at, "%s", title);
        if (lnv_node_create(ui, wid, &item) != LNV_OK) {
            lnv_free(ui->alloc, ctxs, (size_t)st->col_count * sizeof(LnvWtbColMenuCtx_), LNV_ALIGNOF(LnvWtbColMenuCtx_));
            lnv_node_destroy(ui, root);
            return;
        }
        (void)lnv_node_set_string(ui, item, LNV_PROP_TEXT, label);
        (void)lnv_node_set_bool(ui, item, LNV_PROP_ENABLED, can_toggle);
        ctxs[i].ui = ui;
        ctxs[i].table_view = table_view;
        ctxs[i].popup = root;
        ctxs[i].column_id = st->columns[i].desc.column_id;
        if (lnv_node_on(ui, item, LNV_UI_EVENT_CLICK, 0u, lnv_wtb_col_menu_item_cb_, &ctxs[i], NULL) != LNV_OK ||
            lnv_node_append(ui, list_host, item) != LNV_OK) {
            lnv_node_destroy(ui, item);
            lnv_free(ui->alloc, ctxs, (size_t)st->col_count * sizeof(LnvWtbColMenuCtx_), LNV_ALIGNOF(LnvWtbColMenuCtx_));
            lnv_node_destroy(ui, root);
            return;
        }
    }
    pd = lnv_popup_desc_default();
    pd.content = root;
    pd.anchor = table_view;
    pd.placement = LNV_POPUP_POINTER;
    pd.flags = LNV_POPUP_LIGHT_DISMISS;
    if (lnv_uipop_open_custom_(ui, &pd, true, pointer_pos, false) != LNV_OK) {
        lnv_free(ui->alloc, ctxs, (size_t)st->col_count * sizeof(LnvWtbColMenuCtx_), LNV_ALIGNOF(LnvWtbColMenuCtx_));
        lnv_node_destroy(ui, root);
        return;
    }
    st->col_menu_popup = root;
    st->col_menu_ctxs = ctxs;
    st->col_menu_ctx_count = st->col_count;
}

/* `beside`: behind the last column; UINT32_MAX for that one itself, or `fallback` if there is none. */
static uint32_t lnv_wtb_hit_col_at_x_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 scroll, float ptx, uint32_t fallback, uint32_t beside)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)n->widget_state;
    LnvRect cr = lnv_wtb_local_cr_(n);
    bool is_rtl = (n->layout_cache.direction == 2u);
    float col_x = cr.x + lnv_wtb_first_col_x_(ui, n, cr.w, scroll.x);
    uint32_t c, last_vis = fallback;
    for (c = 0u; c < st->col_count; ++c) {
        float cw, cx;
        if (st->columns[c].desc.hidden) continue;
        last_vis = c;
        cw = st->columns[c].desc.width_dip;
        cx = is_rtl ? (col_x - cw) : col_x;
        if (ptx >= cx && ptx < cx + cw) return c;
        col_x = is_rtl ? (col_x - cw) : (col_x + cw);
    }
    return beside != UINT32_MAX ? beside : last_vis;
}

/* What a click on its header does. */
static LnvResult lnv_wtb_sort_by_(LnvUi *ui, LnvNode table_view, const LnvUiTableViewState_ *st, uint32_t col_idx)
{
    const uint32_t col_id = st->columns[col_idx].desc.column_id;
    const bool up = st->sort_col_id == col_id && st->sort_dir == LNV_SORT_ASC;
    if (!st->columns[col_idx].desc.sortable) return LNV_ERR_UNSUPPORTED;
    return lnv_table_view_request_sort(ui, table_view, col_id, up ? LNV_SORT_DESC : LNV_SORT_ASC, NULL);
}

static bool lnv_wtb_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL || event == NULL) return false;
    if ((n->states & LNV_STATE_DISABLED) != 0u && event->type != LNV_UI_EVENT_POINTER_CANCEL) return false;

    if (event->type == LNV_UI_EVENT_POINTER_LEAVE) {
        if (st->hovered_row != -1 || st->hovered_col != -1) {
            st->hovered_row = -1;
            st->hovered_col = -1;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_WHEEL && event->input != NULL) {
        LnvRect cr = lnv_wtb_local_cr_(n);
        float body_h = st->last_body_h > 0.0f ? st->last_body_h : cr.h;
        float avail_h = lnv_wtb_avail_h_(self->ui, n, body_h);
        LnvVec2 wheel = lnv_uiev_wheel_delta_(event->input, lnv_vec2(lnv_uiscroll_wheel_view_(self->ui, n).x,
                                                                    avail_h > 0.0f ? avail_h : body_h));
        if (n->layout_cache.direction == 2u) wheel.x = -wheel.x; /* the first column is on the right */
        if (!lnv_uiscroll_add_(self->ui, self->node, wheel, event->input)) return false;
        event->handled = true;
        return true;
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && !st->resizing && !st->hdr_dragging) {
        LnvRect cr = lnv_wtb_local_cr_(n);
        float ptx = event->position.x;
        float pty = event->position.y;
        float hdr_h = lnv_wtb_show_header_(self->ui, n)
                          ? fmaxf(12.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                          : 0.0f;
        float row_h = fmaxf(8.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
        double sx = 0.0, sy = 0.0;
        bool is_rtl = (n->layout_cache.direction == 2u);
        int32_t next_row = -1, next_col = -1;
        lnv_wtb_scroll_d_(self->ui, n, &sx, &sy);
        st->over_edge = false;
        if (isfinite(ptx) && isfinite(pty) && ptx >= cr.x && ptx < cr.x + cr.w && pty >= cr.y &&
            pty < cr.y + cr.h) {
            if (hdr_h > 0.0f && pty < cr.y + hdr_h) {
                float col_x = cr.x + lnv_wtb_first_col_x_(self->ui, n, cr.w, (float)sx);
                uint32_t c;
                for (c = 0u; c < st->col_count; ++c) {
                    float cw, cx;
                    if (st->columns[c].desc.hidden) continue;
                    cw = st->columns[c].desc.width_dip;
                    cx = is_rtl ? (col_x - cw) : col_x;
                    if (st->columns[c].desc.resizable && fabsf(ptx - (is_rtl ? cx : cx + cw)) <= LNV_WTB_RESIZE_HIT_HALF_DIP) {
                        st->over_edge = true;
                    }
                    if (next_col < 0 && ptx >= cx && ptx < cx + cw) next_col = (int32_t)c;
                    col_x = is_rtl ? (col_x - cw) : (col_x + cw);
                }
            } else if (pty >= cr.y + hdr_h && st->row_count > 0u) {
                double lead_h = (double)lnv_uiscroll_insets_(self->ui, n).top;
                double raw = floor(((double)(pty - (cr.y + hdr_h)) - lead_h + sy) / (double)row_h);
                if (isfinite(raw) && raw >= 0.0 && raw < (double)st->row_count) next_row = (int32_t)raw;
            }
        }
        if (next_row != st->hovered_row || next_col != st->hovered_col) {
            st->hovered_row = next_row;
            st->hovered_col = next_col;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL) {
        LnvRect cr = lnv_wtb_local_cr_(n);
        float ptx = event->position.x;
        float pty = event->position.y;
        float hdr_h = lnv_wtb_show_header_(self->ui, n)
                          ? fmaxf(12.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                          : 0.0f;
        float row_h = fmaxf(8.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
        double sx = 0.0, sy = 0.0;
        bool is_rtl = (n->layout_cache.direction == 2u);
        LnvPointerButton btn = event->input->u.pointer.button;
        uint64_t ptr_id = event->input->u.pointer.pointer_id;
        float input_x = event->input->u.pointer.x;
        float input_y = event->input->u.pointer.y;
        LnvKeyMods mods = event->input->u.pointer.mods;
        lnv_wtb_scroll_d_(self->ui, n, &sx, &sy);

        if (!isfinite(ptx) || !isfinite(pty) || ptx < cr.x || ptx >= cr.x + cr.w ||
            pty < cr.y || pty >= cr.y + cr.h) {
            return false;
        }

        st->single_on_release = false;
        if (hdr_h > 0.0f && pty < cr.y + hdr_h) {
            if (btn == LNV_BUTTON_RIGHT) {
                (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
                if (lnv_wtb_resolve_(self->ui, self->node, &st, &n) == LNV_OK) {
                    lnv_wtb_open_col_menu_(self->ui, self->node, st, lnv_vec2(input_x, input_y));
                }
                return true;
            }
            if (btn == LNV_BUTTON_LEFT) {
                float col_x = cr.x + lnv_wtb_first_col_x_(self->ui, n, cr.w, (float)sx);
                uint32_t c;
                for (c = 0u; c < st->col_count; ++c) {
                    float cw, cx, edge_x;
                    if (st->columns[c].desc.hidden) continue;
                    cw = st->columns[c].desc.width_dip;
                    cx = is_rtl ? (col_x - cw) : col_x;
                    edge_x = is_rtl ? cx : (cx + cw);
                    if (st->columns[c].desc.resizable && fabsf(ptx - edge_x) <= LNV_WTB_RESIZE_HIT_HALF_DIP) {
                        uint32_t col_id = st->columns[c].desc.column_id;
                        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
                        if (lnv_wtb_resolve_(self->ui, self->node, &st, &n) != LNV_OK) return true;
                        {
                            int32_t ci = lnv_wtb_find_col_idx_(st, col_id);
                            if (ci < 0) return true;
                            st->focused_col_id = col_id;
                            st->resizing = true;
                            st->resize_changed = false;
                            st->resize_col_idx = (uint32_t)ci;
                            st->resize_ptr_id = ptr_id;
                            st->resize_start_x = input_x;
                            st->resize_start_w = st->columns[ci].desc.width_dip;
                            (void)lnv_node_capture_pointer(self->ui, self->node, ptr_id);
                        }
                        return true;
                    }
                    if (ptx >= cx && ptx < cx + cw) {
                        uint32_t col_id = st->columns[c].desc.column_id;
                        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
                        if (lnv_wtb_resolve_(self->ui, self->node, &st, &n) != LNV_OK) return true;
                        {
                            int32_t ci = lnv_wtb_find_col_idx_(st, col_id);
                            if (ci < 0) return true;
                            st->focused_col_id = col_id;
                            st->hdr_dragging = true;
                            st->hdr_drag_moved = false;
                            st->hdr_drag_col_idx = (uint32_t)ci;
                            st->hdr_drag_col_id = col_id;
                            st->hdr_drag_target_idx = (uint32_t)ci;
                            st->hdr_drag_start_x = ptx;
                            st->hdr_drag_ptr_id = ptr_id;
                            (void)lnv_node_capture_pointer(self->ui, self->node, ptr_id);
                            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
                        }
                        return true;
                    }
                    col_x = is_rtl ? (col_x - cw) : (col_x + cw);
                }
            }
        } else if (btn == LNV_BUTTON_LEFT && pty >= cr.y + hdr_h && st->row_count > 0u) {
            double lead_h = (double)lnv_uiscroll_insets_(self->ui, n).top;
            double raw = floor(((double)(pty - (cr.y + hdr_h)) - lead_h + sy) / (double)row_h);
            if (isfinite(raw) && raw >= 0.0 && raw < (double)st->row_count) {
                uint32_t row = (uint32_t)raw;
                bool shift = (mods & LNV_MOD_SHIFT) != 0u;
                bool ctrl = (mods & (LNV_MOD_CTRL | LNV_MOD_SUPER | LNV_MOD_PRIMARY)) != 0u;
                uint32_t sel_mode;
                (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
                if (lnv_wtb_resolve_(self->ui, self->node, &st, &n) != LNV_OK ||
                    (n->states & LNV_STATE_DISABLED) != 0u || row >= st->row_count) {
                    return true;
                }
                (void)lnv_uiev_can_reorder_(self->ui, n); /* tells the application if it has forgotten something */
                sel_mode = lnv_wtb_selection_mode_(self->ui, n);
                if (sel_mode == 0u) return true;
                if (sel_mode == 2u && !shift && !ctrl && event->input->u.pointer.pointer_type != LNV_POINTER_TOUCH &&
                    lnv_hashmap_u64_count(&st->selected_keys) > 1u && lnv_wtb_press_selected_(self->ui, self->node, st, row)) {
                    return true;
                }
                if (sel_mode == 2u && shift && st->anchor_row < st->row_count) {
                    (void)lnv_wtb_select_range_(self->ui, self->node, st, st->anchor_row, row, row);
                } else if (sel_mode == 2u && ctrl) {
                    (void)lnv_wtb_toggle_row_(self->ui, self->node, st, row);
                } else {
                    (void)lnv_table_view_set_selected_row(self->ui, self->node, row, true);
                }
                return true;
            }
        }
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && event->input != NULL && st->resizing &&
        event->input->u.pointer.pointer_id == st->resize_ptr_id) {
        if (st->resize_col_idx < st->col_count) {
            LnvWtbColumn_ *col = &st->columns[st->resize_col_idx];
            float dx = event->input->u.pointer.x - st->resize_start_x;
            float nw = st->resize_start_w + ((n->layout_cache.direction == 2u) ? -dx : dx);
            float min_w = fmaxf(8.0f, col->desc.min_width_dip);
            if (nw < min_w) nw = min_w;
            if (col->desc.max_width_dip > 0.0f && nw > col->desc.max_width_dip) nw = col->desc.max_width_dip;
            if (fabsf(nw - col->desc.width_dip) > 0.01f) {
                col->desc.width_dip = nw;
                st->resize_changed = true;
                lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            }
            return true;
        }
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && event->input != NULL && st->hdr_dragging &&
        event->input->u.pointer.pointer_id == st->hdr_drag_ptr_id) {
        double sx = 0.0, sy = 0.0;
        LnvVec2 scroll;
        lnv_wtb_scroll_d_(self->ui, n, &sx, &sy);
        scroll = lnv_vec2((float)sx, (float)sy);
        if (fabsf(event->position.x - st->hdr_drag_start_x) >= LNV_WTB_DRAG_THRESHOLD_DIP) {
            st->hdr_drag_moved = true;
        }
        if (st->hdr_drag_moved) {
            uint32_t t = lnv_wtb_hit_col_at_x_(self->ui, n, scroll, event->position.x, st->hdr_drag_col_idx, UINT32_MAX);
            if (t != st->hdr_drag_target_idx) {
                st->hdr_drag_target_idx = t;
                lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            }
        }
        return true;
    }

    if ((event->type == LNV_UI_EVENT_POINTER_UP || event->type == LNV_UI_EVENT_POINTER_CANCEL) && st->resizing &&
        (event->input == NULL || event->input->u.pointer.pointer_id == st->resize_ptr_id)) {
        bool changed = st->resize_changed;
        uint64_t pid = st->resize_ptr_id;
        st->resizing = false;
        st->resize_changed = false;
        (void)lnv_ui_release_pointer(self->ui, pid);
        if (changed) {
            lnv_wtb_emit_col_state_change_(self->ui, self->node);
        }
        return true;
    }

    if ((event->type == LNV_UI_EVENT_POINTER_UP || event->type == LNV_UI_EVENT_POINTER_CANCEL) && st->hdr_dragging &&
        (event->input == NULL || event->input->u.pointer.pointer_id == st->hdr_drag_ptr_id)) {
        bool moved = st->hdr_drag_moved;
        uint32_t from = st->hdr_drag_col_idx;
        uint32_t to = st->hdr_drag_target_idx;
        uint32_t col_id = st->hdr_drag_col_id;
        uint64_t pid = st->hdr_drag_ptr_id;
        bool is_up = (event->type == LNV_UI_EVENT_POINTER_UP);
        st->hdr_dragging = false;
        st->hdr_drag_moved = false;
        (void)lnv_ui_release_pointer(self->ui, pid);
        if (is_up) {
            if (moved && from != to && from < st->col_count && to < st->col_count) {
                lnv_wtb_reorder_col_(st, from, to);
                lnv_wtb_emit_col_state_change_(self->ui, self->node);
            } else if (!moved) {
                int32_t ci = lnv_wtb_find_col_idx_(st, col_id);
                if (ci >= 0) (void)lnv_wtb_sort_by_(self->ui, self->node, st, (uint32_t)ci);
            }
        }
        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        return true;
    }

    if (st->single_on_release && event->input != NULL &&
        (event->type == LNV_UI_EVENT_POINTER_CANCEL ||
         (event->type == LNV_UI_EVENT_POINTER_UP && (event->input->u.pointer.button == LNV_BUTTON_LEFT ||
                                                     event->input->u.pointer.button == LNV_BUTTON_NONE)))) {
        st->single_on_release = false; /* a drag cancels the press, and leaves the rows selected */
        if (event->type == LNV_UI_EVENT_POINTER_UP && st->primary_selected < st->row_count &&
            lnv_wtb_selection_mode_(self->ui, n) == 2u) {
            (void)lnv_table_view_set_selected_row(self->ui, self->node, st->primary_selected, true);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        LnvKey k = event->input->u.key.key;
        LnvKeyMods mods = event->input->u.key.mods;
        bool shift = (mods & LNV_MOD_SHIFT) != 0u;
        bool alt = (mods & LNV_MOD_ALT) != 0u;
        bool ctrl = (mods & (LNV_MOD_CTRL | LNV_MOD_SUPER | LNV_MOD_PRIMARY)) != 0u;
        bool is_rtl = (n->layout_cache.direction == 2u);
        uint32_t sel_mode = lnv_wtb_selection_mode_(self->ui, n);

        /* Plain Left/Right: move focused visible column (RTL-reversed), scrolling it into view. */
        if (!alt && !shift && !ctrl && (k == LNV_KEY_LEFT || k == LNV_KEY_RIGHT) && st->col_count > 1u) {
            int32_t ci = lnv_wtb_ensure_focused_col_(st);
            if (ci >= 0) {
                int dir = ((k == LNV_KEY_RIGHT) ? 1 : -1) * (is_rtl ? -1 : 1);
                int32_t target = ci + dir;
                while (target >= 0 && (uint32_t)target < st->col_count && st->columns[target].desc.hidden) {
                    target += dir;
                }
                if (target >= 0 && (uint32_t)target < st->col_count) {
                    st->focused_col_id = st->columns[target].desc.column_id;
                    lnv_wtb_ensure_col_visible_(self->ui, self->node, st, n, (uint32_t)target);
                    lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
                }
            }
            return true;
        }

        /* Alt+Left/Right: reorder focused visible column (RFC-0023 §11). */
        if (alt && (k == LNV_KEY_LEFT || k == LNV_KEY_RIGHT) && st->col_count > 1u) {
            int32_t ci = lnv_wtb_ensure_focused_col_(st);
            if (ci >= 0) {
                int dir = ((k == LNV_KEY_RIGHT) ? 1 : -1) * (is_rtl ? -1 : 1);
                int32_t target = ci + dir;
                while (target >= 0 && (uint32_t)target < st->col_count && st->columns[target].desc.hidden) {
                    target += dir;
                }
                if (target >= 0 && (uint32_t)target < st->col_count) {
                    lnv_wtb_reorder_col_(st, (uint32_t)ci, (uint32_t)target);
                    lnv_wtb_emit_col_state_change_(self->ui, self->node);
                }
            }
            return true;
        }

        /* Shift+Left/Right: resize focused column width (RFC-0023 §11). */
        if (shift && (k == LNV_KEY_LEFT || k == LNV_KEY_RIGHT) && st->col_count > 0u) {
            int32_t ci = lnv_wtb_ensure_focused_col_(st);
            if (ci >= 0 && st->columns[ci].desc.resizable) {
                LnvWtbColumn_ *col = &st->columns[ci];
                float delta = ((k == LNV_KEY_RIGHT) ? LNV_WTB_COL_STEP_DIP : -LNV_WTB_COL_STEP_DIP) *
                              (is_rtl ? -1.0f : 1.0f);
                float min_w = fmaxf(8.0f, col->desc.min_width_dip);
                float nw = col->desc.width_dip + delta;
                if (nw < min_w) nw = min_w;
                if (col->desc.max_width_dip > 0.0f && nw > col->desc.max_width_dip) nw = col->desc.max_width_dip;
                if (fabsf(nw - col->desc.width_dip) > 0.01f) {
                    col->desc.width_dip = nw;
                    lnv_wtb_emit_col_state_change_(self->ui, self->node);
                }
            }
            return true;
        }

        if (lnv_uiev_reorder_key_(self->ui, n, &event->input->u.key)) return true;

        /* Space: sort by focused column (Ctrl+Space toggles row in multi-select mode). */
        if (k == LNV_KEY_SPACE) {
            if (ctrl && sel_mode == 2u && st->row_count > 0u) {
                uint32_t cur = (st->primary_selected < st->row_count) ? st->primary_selected : 0u;
                (void)lnv_wtb_toggle_row_(self->ui, self->node, st, cur);
                return true;
            }
            if (st->col_count > 0u) {
                int32_t ci = lnv_wtb_ensure_focused_col_(st);
                if (ci >= 0 && st->columns[ci].desc.sortable) {
                    uint32_t cid = st->columns[ci].desc.column_id;
                    LnvSortDirection next_dir =
                        (st->sort_col_id == cid && st->sort_dir == LNV_SORT_ASC) ? LNV_SORT_DESC : LNV_SORT_ASC;
                    (void)lnv_table_view_request_sort(self->ui, self->node, cid, next_dir, NULL);
                    return true;
                }
            }
        }

        if (st->row_count > 0u) {
            bool has_cur = (st->primary_selected < st->row_count);
            uint32_t cur = has_cur ? st->primary_selected : 0u;
            uint32_t next = cur;
            bool moved = false;

            if (k == LNV_KEY_DOWN) {
                next = !has_cur ? 0u : ((cur + 1u < st->row_count) ? (cur + 1u) : cur);
                moved = true;
            } else if (k == LNV_KEY_UP) {
                next = !has_cur ? 0u : ((cur > 0u) ? (cur - 1u) : 0u);
                moved = true;
            } else if (k == LNV_KEY_HOME) {
                next = 0u;
                moved = true;
            } else if (k == LNV_KEY_END) {
                next = st->row_count - 1u;
                moved = true;
            } else if (k == LNV_KEY_PAGEDOWN || k == LNV_KEY_PAGEUP) {
                float row_h = fmaxf(8.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
                float hdr_h = lnv_wtb_show_header_(self->ui, n)
                                  ? fmaxf(12.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                                  : 0.0f;
                float body_h = (st->last_body_h > 0.0f) ? st->last_body_h : fmaxf(0.0f, lnv_wtb_local_cr_(n).h - hdr_h);
                uint32_t page = (uint32_t)fmax(1.0, floor((double)lnv_wtb_avail_h_(self->ui, n, body_h) / (double)row_h));
                if (k == LNV_KEY_PAGEDOWN) {
                    uint32_t target = has_cur ? (cur + page) : (page > 0u ? (page - 1u) : 0u);
                    next = (target < st->row_count) ? target : (st->row_count - 1u);
                } else {
                    next = (has_cur && cur > page) ? (cur - page) : 0u;
                }
                moved = true;
            } else if (k == LNV_KEY_RETURN) {
                LnvListItemEventArgs args;
                args.index = cur;
                args.key = lnv_wtb_row_key_(st->model, cur);
                (void)lnv_uiev_dispatch_ext_(self->ui, self->node, LNV_UI_EVENT_ITEM_ACTIVATE, LNV_ROUTING_BUBBLE, &args);
                return true;
            } else if (ctrl && (k == (LnvKey)'a' || k == (LnvKey)'A') && sel_mode == 2u &&
                       st->row_count <= LNV_LIST_MAX_ITEMS) {
                (void)lnv_wtb_select_range_(self->ui, self->node, st, 0u, st->row_count - 1u, cur);
                return true;
            }

            if (moved && sel_mode != 0u) {
                if (sel_mode == 2u && shift && st->anchor_row < st->row_count) {
                    (void)lnv_wtb_select_range_(self->ui, self->node, st, st->anchor_row, next, next);
                } else if (sel_mode == 2u && ctrl) {
                    st->single_on_release = false;
                    st->primary_selected = next;
                    lnv_wtb_ask_primary_key_(st);
                    lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
                } else {
                    (void)lnv_table_view_set_selected_row(self->ui, self->node, next, true);
                }
                if (lnv_wtb_resolve_(self->ui, self->node, &st, &n) == LNV_OK) {
                    lnv_wtb_ensure_row_visible_(self->ui, self->node, st, n, next);
                }
                return true;
            }
        }
    }
    return false;
}

static void lnv_wtb_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LNV_UNUSED(self);
    out->role = LNV_ROLE_TABLE;
}

/* ==== Public TableView API =================================================================== */

static LnvResult lnv_wtb_set_columns_(LnvUi *ui, LnvNode table_view,
                                      const LnvTableColumnDesc *columns, uint32_t count)
{
    LnvUiTableViewState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvWtbColumn_ *next = NULL;
    uint32_t i;
    LnvResult r;

    if (count > LNV_WTB_MAX_COLUMNS) return LNV_ERR_LIMIT_EXCEEDED;
    if (count > 0u && columns == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wtb_resolve_mutable_(ui, table_view, "lnv_table_view_set_columns", &st, &n);
    if (r != LNV_OK) return r;

    for (i = 0u; i < count; ++i) {
        uint32_t j;
        LnvTableColumnDesc d = lnv_table_column_desc_default();
        float min_w;
        if (columns[i].size != 0u && columns[i].size < (uint32_t)sizeof(LnvTableColumnDesc)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (columns[i].size != 0u) d = columns[i];
        if (!isfinite(d.min_width_dip) || !isfinite(d.width_dip) || !isfinite(d.max_width_dip)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        min_w = (d.min_width_dip < 8.0f) ? 8.0f : d.min_width_dip;
        if (d.max_width_dip > 0.0f && (d.max_width_dip < d.min_width_dip || d.max_width_dip < min_w)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        for (j = i + 1u; j < count; ++j) {
            if (columns[j].column_id == columns[i].column_id) {
                return LNV_ERR_INVALID_ARGUMENT;
            }
        }
    }

    if (count > 0u) {
        size_t bytes = 0u;
        if (lnv_mul_overflow_size((size_t)count, sizeof(LnvWtbColumn_), &bytes)) return LNV_ERR_OVERFLOW;
        next = (LnvWtbColumn_ *)lnv_alloc(ui->alloc, bytes, LNV_ALIGNOF(LnvWtbColumn_));
        if (next == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(next, 0, bytes);
        for (i = 0u; i < count; ++i) {
            LnvTableColumnDesc d = lnv_table_column_desc_default();
            if (columns[i].size != 0u) d = columns[i];
            if (!isfinite(d.min_width_dip) || d.min_width_dip < 8.0f) d.min_width_dip = 8.0f;
            if (!isfinite(d.width_dip) || d.width_dip < d.min_width_dip) d.width_dip = d.min_width_dip;
            if (d.max_width_dip > 0.0f && isfinite(d.max_width_dip) && d.width_dip > d.max_width_dip) {
                d.width_dip = d.max_width_dip;
            }
            next[i].desc = d;
            next[i].desc.title_utf8 = NULL;
            if (columns[i].title_utf8 != NULL) {
                size_t len = strlen(columns[i].title_utf8);
                if (len > LNV_WTB_MAX_TITLE_BYTES) {
                    len = LNV_WTB_MAX_TITLE_BYTES;
                    while (len > 0u && (((uint8_t)columns[i].title_utf8[len]) & 0xC0u) == 0x80u) --len;
                }
                next[i].title_copy = (char *)lnv_alloc(ui->alloc, len + 1u, 1u);
                if (next[i].title_copy == NULL) {
                    uint32_t j;
                    for (j = 0u; j < i; ++j) {
                        if (next[j].title_copy != NULL) lnv_free(ui->alloc, next[j].title_copy, next[j].title_len + 1u, 1u);
                    }
                    lnv_free(ui->alloc, next, bytes, LNV_ALIGNOF(LnvWtbColumn_));
                    return LNV_ERR_OUT_OF_MEMORY;
                }
                memcpy(next[i].title_copy, columns[i].title_utf8, len);
                next[i].title_copy[len] = '\0';
                next[i].title_len = len;
            }
        }
    }

    lnv_wtb_close_col_menu_(ui, st, true);
    lnv_wtb_clear_pool_(ui, st);
    n = lnv_ui_get_node_(ui, table_view);
    if (n == NULL || n->widget_state == NULL) {
        if (next != NULL) {
            for (i = 0u; i < count; ++i) {
                if (next[i].title_copy != NULL) lnv_free(ui->alloc, next[i].title_copy, next[i].title_len + 1u, 1u);
            }
            lnv_free(ui->alloc, next, (size_t)count * sizeof(LnvWtbColumn_), LNV_ALIGNOF(LnvWtbColumn_));
        }
        return LNV_ERR_STALE_HANDLE;
    }
    st = (LnvUiTableViewState_ *)n->widget_state;
    if (st->resizing) {
        (void)lnv_ui_release_pointer(ui, st->resize_ptr_id);
        st->resizing = false;
        st->resize_changed = false;
        st->resize_col_idx = 0u;
    }
    if (st->hdr_dragging) {
        (void)lnv_ui_release_pointer(ui, st->hdr_drag_ptr_id);
        st->hdr_dragging = false;
        st->hdr_drag_moved = false;
        st->hdr_drag_col_idx = 0u;
        st->hdr_drag_target_idx = 0u;
        st->hdr_drag_col_id = 0u;
    }
    lnv_wtb_free_columns_(ui, st);
    st->columns = next;
    st->col_count = count;
    st->col_cap = count;
    st->struct_version++;
    /* Invalidate any in-flight background sort against the old column set (33#11). */
    st->sort_epoch++;
    st->sort_pending = false;
    st->sort_dir = LNV_SORT_NONE;
    st->sort_col_id = 0u;
    st->committed_epoch = 0ull;
    (void)lnv_wtb_ensure_focused_col_(st);

    lnv_uisem_notify_parts_structure_(ui, table_view);
    lnv_ui_mark_node_dirty_handle_(ui, table_view,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_table_view_set_columns(LnvUi *ui, LnvNode table_view,
                                     const LnvTableColumnDesc *columns, uint32_t count)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, table_view, lnv_wtb_set_columns_(ui, table_view, columns, count)) : r;
}

LnvResult lnv_table_view_get_column_states(const LnvUi *ui, LnvNode node,
                                           LnvTableColumnState *out, uint32_t max,
                                           uint32_t *out_total)
{
    LnvUiTableViewState_ *st = NULL;
    uint32_t i, copy_n;
    LnvResult r;
    if (out == NULL && max > 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wtb_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    copy_n = (st->col_count < max) ? st->col_count : max;
    if (out != NULL) {
        for (i = 0u; i < copy_n; ++i) {
            out[i] = lnv_table_column_state_default();
            out[i].column_id = st->columns[i].desc.column_id;
            out[i].width_dip = st->columns[i].desc.width_dip;
            out[i].hidden = st->columns[i].desc.hidden;
        }
    }
    if (out_total != NULL) *out_total = st->col_count;
    return LNV_OK;
}

static LnvResult lnv_wtb_set_column_states_(LnvUi *ui, LnvNode node,
                                            const LnvTableColumnState *states, uint32_t count)
{
    LnvUiTableViewState_ *st = NULL;
    LnvWtbColumn_ *next = NULL;
    bool *placed = NULL;
    size_t col_bytes = 0u, placed_bytes = 0u;
    uint32_t i, out_idx = 0u;
    LnvResult r;

    if (states == NULL && count > 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wtb_resolve_mutable_(ui, node, "lnv_table_view_set_column_states", &st, NULL);
    if (r != LNV_OK) return r;

    for (i = 0u; i < count; ++i) {
        uint32_t j;
        if (states[i].size != 0u && states[i].size < (uint32_t)sizeof(LnvTableColumnState)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (!isfinite(states[i].width_dip)) return LNV_ERR_INVALID_ARGUMENT;
        if (lnv_wtb_find_col_idx_(st, states[i].column_id) >= 0) {
            for (j = i + 1u; j < count; ++j) {
                if (states[j].column_id == states[i].column_id) {
                    return LNV_ERR_INVALID_ARGUMENT;
                }
            }
        }
    }

    if (st->col_count == 0u) return LNV_OK;
    if (lnv_mul_overflow_size((size_t)st->col_count, sizeof(LnvWtbColumn_), &col_bytes) ||
        lnv_mul_overflow_size((size_t)st->col_count, sizeof(bool), &placed_bytes)) {
        return LNV_ERR_OVERFLOW;
    }
    next = (LnvWtbColumn_ *)lnv_alloc(ui->alloc, col_bytes, LNV_ALIGNOF(LnvWtbColumn_));
    placed = (bool *)lnv_alloc(ui->alloc, placed_bytes, LNV_ALIGNOF(bool));
    if (next == NULL || placed == NULL) {
        if (next != NULL) lnv_free(ui->alloc, next, col_bytes, LNV_ALIGNOF(LnvWtbColumn_));
        if (placed != NULL) lnv_free(ui->alloc, placed, placed_bytes, LNV_ALIGNOF(bool));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(placed, 0, placed_bytes);

    for (i = 0u; i < count; ++i) {
        int32_t idx = lnv_wtb_find_col_idx_(st, states[i].column_id);
        float min_w, nw;
        if (idx < 0) continue; /* Unknown columns ignored (RFC-0023 §11). */
        next[out_idx] = st->columns[idx];
        min_w = fmaxf(8.0f, next[out_idx].desc.min_width_dip);
        nw = states[i].width_dip;
        if (nw < min_w) nw = min_w;
        if (next[out_idx].desc.max_width_dip > 0.0f && nw > next[out_idx].desc.max_width_dip) {
            nw = next[out_idx].desc.max_width_dip;
        }
        next[out_idx].desc.width_dip = nw;
        next[out_idx].desc.hidden = states[i].hidden;
        placed[idx] = true;
        out_idx++;
    }
    for (i = 0u; i < st->col_count; ++i) {
        if (!placed[i]) {
            next[out_idx++] = st->columns[i];
        }
    }
    lnv_free(ui->alloc, placed, placed_bytes, LNV_ALIGNOF(bool));
    lnv_free(ui->alloc, st->columns, (size_t)st->col_cap * sizeof(LnvWtbColumn_), LNV_ALIGNOF(LnvWtbColumn_));
    st->columns = next;
    st->col_cap = st->col_count;
    st->struct_version++;
    if (st->resizing) {
        (void)lnv_ui_release_pointer(ui, st->resize_ptr_id);
        st->resizing = false;
        st->resize_changed = false;
        st->resize_col_idx = 0u;
    }
    if (st->hdr_dragging) {
        (void)lnv_ui_release_pointer(ui, st->hdr_drag_ptr_id);
        st->hdr_dragging = false;
        st->hdr_drag_moved = false;
        st->hdr_drag_col_idx = 0u;
        st->hdr_drag_target_idx = 0u;
        st->hdr_drag_col_id = 0u;
    }
    (void)lnv_wtb_ensure_focused_col_(st);
    lnv_uisem_notify_parts_structure_(ui, node);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_table_view_set_column_states(LnvUi *ui, LnvNode node,
                                           const LnvTableColumnState *states, uint32_t count)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, node, lnv_wtb_set_column_states_(ui, node, states, count)) : r;
}

static LnvResult lnv_wtb_set_model_(LnvUi *ui, LnvNode table_view, LnvListModel *model)
{
    LnvUiTableViewState_ *st = NULL;
    LnvListModel *old;
    uint64_t new_tok = 0ull, old_tok;
    uint32_t count;
    LnvResult r = lnv_wtb_resolve_mutable_(ui, table_view, "lnv_table_view_set_model", &st, NULL);
    if (r != LNV_OK) return r;
    if (model != NULL && (model->vtbl == NULL || model->vtbl->size < sizeof(LnvListModelVtbl))) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    /* Subscribe to new model FIRST so failure preserves old model & selection (39#12). The old one hears of it last: the
     * application can set a model in each of these calls, and the table then has one or the other, never both. */
    if (model != NULL && model->vtbl->subscribe != NULL) {
        r = model->vtbl->subscribe(model, lnv_wtb_on_model_changed_, st, &new_tok);
        if (r != LNV_OK) return r;
    }
    count = lnv_wtb_model_count_(model);
    old = st->model;
    old_tok = st->model_token;
    st->model = model;
    st->model_token = new_tok;
    st->row_count = count;
    st->struct_version++;
    st->needs_rebind_all = true; /* the keys of the new model can be the same */
    lnv_hashmap_u64_clear(&st->selected_keys);
    st->primary_selected = LNV_LIST_NO_INDEX;
    st->primary_key = 0ull;
    st->anchor_row = LNV_LIST_NO_INDEX;
    st->single_on_release = false;
    if (ui->drag != NULL) ui->drag->hooks->rows_changed(ui, table_view, NULL);
    /* Invalidate any in-flight background sort against the old model (33#11). */
    st->sort_epoch++;
    st->sort_pending = false;
    st->sort_dir = LNV_SORT_NONE;
    st->sort_col_id = 0u;
    st->committed_epoch = 0ull;

    lnv_ui_mark_node_dirty_handle_(ui, table_view,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    if (old != NULL && old_tok != 0ull && old->vtbl->unsubscribe != NULL) old->vtbl->unsubscribe(old, old_tok);
    return LNV_OK;
}

LnvResult lnv_table_view_set_model(LnvUi *ui, LnvNode table_view, LnvListModel *model)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, table_view, lnv_wtb_set_model_(ui, table_view, model)) : r;
}

static LnvResult lnv_wtb_set_delegate_(LnvUi *ui, LnvNode table_view,
                                       const LnvTableCellDelegate *delegate)
{
    LnvUiTableViewState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wtb_resolve_mutable_(ui, table_view, "lnv_table_view_set_delegate", &st, &n);
    if (r != LNV_OK) return r;

    if (delegate != NULL && delegate->size != 0u && delegate->size < (uint32_t)sizeof(LnvTableCellDelegate)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (st->unbinding > 0u) { /* the application may free what the old one has, and that still gets the other cells back */
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_table_view_set_delegate: called from unbind_cell of the same table");
    }
    if (ui->drag != NULL) ui->drag->hooks->rows_unmake(ui, table_view);
    lnv_wtb_clear_pool_(ui, st);
    n = lnv_ui_get_node_(ui, table_view);
    if (n == NULL || n->widget_state == NULL) return LNV_ERR_STALE_HANDLE;
    st = (LnvUiTableViewState_ *)n->widget_state;
    st->struct_version++;
    if (delegate == NULL) {
        st->delegate = lnv_table_cell_delegate_default();
        st->has_delegate = false;
    } else {
        st->delegate = *delegate;
        st->has_delegate = true;
    }
    lnv_ui_mark_node_dirty_handle_(ui, table_view, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_table_view_set_delegate(LnvUi *ui, LnvNode table_view,
                                      const LnvTableCellDelegate *delegate)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, table_view, lnv_wtb_set_delegate_(ui, table_view, delegate)) : r;
}

static LnvResult lnv_wtb_request_sort_(LnvUi *ui, LnvNode table_view,
                                       uint32_t column_id, LnvSortDirection dir,
                                       uint64_t *out_sort_epoch)
{
    LnvUiTableViewState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    uint32_t i;
    bool found = false;
    LnvTableSortRequestArgs args;
    LnvResult r;

    if (dir > LNV_SORT_DESC) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wtb_resolve_mutable_(ui, table_view, "lnv_table_view_request_sort", &st, &n);
    if (r != LNV_OK) return r;

    for (i = 0u; i < st->col_count; ++i) {
        if (st->columns[i].desc.column_id == column_id) {
            found = true;
            break;
        }
    }
    if (!found) return LNV_ERR_NOT_FOUND;

    for (i = 0u; i < st->col_count; ++i) {                     /* a screen reader hears it of the header, and of the one that it was */
        const uint32_t id = st->columns[i].desc.column_id;
        if (id == column_id || (id == st->sort_col_id && st->sort_dir != LNV_SORT_NONE))
            lnv_uisem_notify_value_(ui, lnv_semantic_id_virtual(table_view, LNV_SCROLL_PART_ID + i));
    }
    st->sort_epoch++;
    st->sort_col_id = column_id;
    st->sort_dir = dir;
    st->sort_pending = true;
    if (out_sort_epoch != NULL) *out_sort_epoch = st->sort_epoch;

    args.column_id = column_id;
    args.direction = dir;
    args.sort_epoch = st->sort_epoch;
    (void)lnv_uiev_dispatch_ext_(ui, table_view, LNV_UI_EVENT_SORT_REQUEST, LNV_ROUTING_BUBBLE, &args);
    lnv_ui_mark_node_dirty_handle_(ui, table_view, LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_table_view_request_sort(LnvUi *ui, LnvNode table_view,
                                      uint32_t column_id, LnvSortDirection dir,
                                      uint64_t *out_sort_epoch)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, table_view,
                                                 lnv_wtb_request_sort_(ui, table_view, column_id, dir, out_sort_epoch)) : r;
}

static LnvResult lnv_wtb_commit_sort_(LnvUi *ui, LnvNode table_view,
                                      uint64_t sort_epoch, uint32_t column_id,
                                      LnvSortDirection dir, bool *out_committed)
{
    LnvUiTableViewState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    const LnvListModel *model;
    LnvResult r;
    if (dir > LNV_SORT_DESC) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wtb_resolve_mutable_(ui, table_view, "lnv_table_view_commit_sort", &st, &n);
    if (r != LNV_OK) return r;

    if (sort_epoch == 0ull || !st->sort_pending || sort_epoch != st->sort_epoch ||
        sort_epoch == st->committed_epoch || column_id != st->sort_col_id || dir != st->sort_dir ||
        (dir != LNV_SORT_NONE && lnv_wtb_find_col_idx_(st, column_id) < 0)) {
        if (out_committed != NULL) *out_committed = false;
        return LNV_OK;
    }
    st->sort_col_id = column_id;
    st->sort_dir = dir;
    st->committed_epoch = sort_epoch;
    st->sort_pending = false;
    st->struct_version++;
    st->needs_rebind_all = true; /* without item_key the keys are row numbers and stay the same */
    model = st->model;
    if (lnv_wtb_count_rows_(st)) lnv_wtb_remap_selection_on_reset_(st);
    if (out_committed != NULL) *out_committed = st->model == model; /* else the rows were not sorted that are there now */
    lnv_ui_mark_node_dirty_handle_(ui, table_view, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_table_view_commit_sort(LnvUi *ui, LnvNode table_view,
                                     uint64_t sort_epoch, uint32_t column_id,
                                     LnvSortDirection dir, bool *out_committed)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, table_view,
                                                 lnv_wtb_commit_sort_(ui, table_view, sort_epoch, column_id, dir, out_committed)) : r;
}

LnvResult lnv_table_view_get_sort_state(const LnvUi *ui, LnvNode table_view,
                                        uint32_t *out_column_id, LnvSortDirection *out_dir,
                                        uint64_t *out_epoch, bool *out_pending)
{
    LnvUiTableViewState_ *st = NULL;
    LnvResult r = lnv_wtb_resolve_(ui, table_view, &st, NULL);
    if (r != LNV_OK) return r;
    if (out_column_id != NULL) *out_column_id = st->sort_col_id;
    if (out_dir != NULL) *out_dir = st->sort_dir;
    if (out_epoch != NULL) *out_epoch = st->sort_epoch;
    if (out_pending != NULL) *out_pending = st->sort_pending;
    return LNV_OK;
}

static LnvResult lnv_wtb_set_selected_row_(LnvUi *ui, LnvNode table_view,
                                           uint32_t row_index, bool clear_others)
{
    LnvUiTableViewState_ *st = NULL;
    uint64_t key = 0ull;
    LnvResult r = lnv_wtb_resolve_mutable_(ui, table_view, "lnv_table_view_set_selected_row", &st, NULL);
    if (r != LNV_OK) return r;

    if (row_index != LNV_LIST_NO_INDEX) {
        const LnvListModel *model = st->model;
        if (row_index >= st->row_count) return LNV_ERR_INVALID_ARGUMENT;
        key = lnv_wtb_row_key_(model, row_index);
        if (st->model != model) return LNV_OK; /* the application has set another one in there: that has no selection */
    }

    st->single_on_release = false; /* that is what counts, also in a handler of the press */
    if (clear_others) {
        if (row_index != LNV_LIST_NO_INDEX) {
            LnvHashMapU64 next;
            lnv_hashmap_u64_init(&next, ui->alloc);
            r = lnv_hashmap_u64_set(&next, key, 2ull);
            if (r != LNV_OK) {
                lnv_hashmap_u64_destroy(&next);
                return r;
            }
            lnv_hashmap_u64_destroy(&st->selected_keys);
            st->selected_keys = next;
            st->primary_selected = row_index;
            st->primary_key = key;
            st->anchor_row = row_index;
        } else {
            lnv_hashmap_u64_clear(&st->selected_keys);
            st->primary_selected = LNV_LIST_NO_INDEX;
            st->primary_key = 0ull;
            st->anchor_row = LNV_LIST_NO_INDEX;
        }
    } else if (row_index != LNV_LIST_NO_INDEX) {
        uint64_t dummy = 0ull;
        if (st->primary_key != 0ull && st->primary_key != key &&
            lnv_hashmap_u64_get(&st->selected_keys, st->primary_key, &dummy)) {
            (void)lnv_hashmap_u64_set(&st->selected_keys, st->primary_key, 1ull);
        }
        r = lnv_hashmap_u64_set(&st->selected_keys, key, 2ull);
        if (r != LNV_OK) return r;
        st->primary_selected = row_index;
        st->primary_key = key;
        st->anchor_row = row_index;
    }
    lnv_wtb_emit_selection_change_(ui, table_view, st);
    lnv_ui_mark_node_dirty_handle_(ui, table_view, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_table_view_set_selected_row(LnvUi *ui, LnvNode table_view,
                                          uint32_t row_index, bool clear_others)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, table_view,
                                                 lnv_wtb_set_selected_row_(ui, table_view, row_index, clear_others)) : r;
}

static LnvResult lnv_wtb_get_selected_rows_(const LnvUi *ui, LnvNode table_view,
                                            uint32_t *out_rows, uint32_t max_rows,
                                            uint32_t *out_total)
{
    LnvUiTableViewState_ *st = NULL;
    LnvResult r;
    size_t cursor = 0u;
    uint64_t k = 0ull, v = 0ull;
    uint32_t total = 0u;

    if (out_total == NULL || (out_rows == NULL && max_rows > 0u)) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wtb_resolve_(ui, table_view, &st, NULL);
    if (r != LNV_OK) return r;

    while (lnv_hashmap_u64_next(&st->selected_keys, &cursor, &k, &v)) {
        uint32_t idx = LNV_LIST_NO_INDEX;
        if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->index_of_key != NULL) {
            idx = st->model->vtbl->index_of_key(st->model, k);
        } else if (k > 0ull && k <= (uint64_t)st->row_count) {
            idx = (uint32_t)(k - 1ull);
        }
        if (idx < st->row_count) {
            if (out_rows != NULL && total < max_rows) out_rows[total] = idx;
            total++;
        }
    }
    *out_total = total;
    return LNV_OK;
}

LnvResult lnv_table_view_get_selected_rows(const LnvUi *ui, LnvNode table_view,
                                           uint32_t *out_rows, uint32_t max_rows,
                                           uint32_t *out_total)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, table_view,
                                                 lnv_wtb_get_selected_rows_(ui, table_view, out_rows, max_rows, out_total)) : r;
}

/* ==== Non-blocking Background Index Merge Sort =============================================== */

typedef struct LnvTableSortJobCtx_ {
    LnvJob job;
    const LnvAllocator *alloc;
    uint32_t *indices;
    uint32_t *scratch;
    uint32_t count;
    LnvTableSortCmpFn cmp;
    void *cmp_user;
    const LnvAtomicU64 *cancel_epoch;
    uint64_t expected_epoch;
    LnvTableSortDoneFn on_done;
    void *done_user;
} LnvTableSortJobCtx_;

static bool lnv_wtb_sort_cancelled_(const LnvAtomicU64 *cancel_epoch, uint64_t expected_epoch)
{
    if (cancel_epoch == NULL) return false;
    return lnv_atomic_load_u64(cancel_epoch, LNV_ORDER_ACQUIRE) != expected_epoch;
}

static void lnv_wtb_sort_worker_(void *user)
{
    LnvTableSortJobCtx_ *ctx = (LnvTableSortJobCtx_ *)user;
    uint32_t *indices = ctx->indices;
    uint32_t *scratch = ctx->scratch;
    uint32_t count = ctx->count;
    LnvTableSortCmpFn cmp = ctx->cmp;
    void *cmp_user = ctx->cmp_user;
    const LnvAtomicU64 *cancel_epoch = ctx->cancel_epoch;
    uint64_t expected_epoch = ctx->expected_epoch;
    LnvTableSortDoneFn on_done = ctx->on_done;
    void *done_user = ctx->done_user;
    const LnvAllocator *alloc = ctx->alloc;
    LnvResult status = LNV_OK;
    size_t width, i, cnt = (size_t)count;

    /* Per LnvJob contract, Lunivect does not touch the LnvJob record once fn starts. */
    lnv_free(alloc, ctx, sizeof(LnvTableSortJobCtx_), LNV_ALIGNOF(LnvTableSortJobCtx_));

    if (lnv_wtb_sort_cancelled_(cancel_epoch, expected_epoch)) {
        on_done(done_user, LNV_ERR_PRECONDITION, expected_epoch);
        return;
    }

    for (width = 1u; width < cnt; width *= 2u) {
        for (i = 0u; i < cnt; i += 2u * width) {
            size_t left = i;
            size_t mid = i + width;
            size_t right = i + 2u * width;
            size_t l, r, k;
            if (mid > cnt) mid = cnt;
            if (right > cnt) right = cnt;
            l = left;
            r = mid;
            for (k = left; k < right; ++k) {
                if ((k & 1023u) == 0u && lnv_wtb_sort_cancelled_(cancel_epoch, expected_epoch)) {
                    status = LNV_ERR_PRECONDITION;
                    break;
                }
                if (l < mid && (r >= right || cmp(indices[l], indices[r], cmp_user) <= 0)) {
                    scratch[k] = indices[l++];
                } else {
                    scratch[k] = indices[r++];
                }
            }
            if (status != LNV_OK) break;
        }
        if (status != LNV_OK) break;
        memcpy(indices, scratch, cnt * sizeof(uint32_t));
        if (width > SIZE_MAX / 2u) break;
    }

    if (status == LNV_OK && lnv_wtb_sort_cancelled_(cancel_epoch, expected_epoch)) {
        status = LNV_ERR_PRECONDITION;
    }
    on_done(done_user, status, expected_epoch);
}

LnvResult lnv_table_sort_index_async(const LnvJobExecutor *executor, LnvJobGroup *group,
                                     const LnvAllocator *allocator,
                                     uint32_t *indices, uint32_t *scratch, uint32_t count,
                                     LnvTableSortCmpFn cmp, void *cmp_user,
                                     const LnvAtomicU64 *cancel_epoch, uint64_t expected_epoch,
                                     LnvTableSortDoneFn on_done, void *done_user)
{
    const LnvAllocator *alloc = (allocator != NULL) ? allocator : lnv_default_allocator();
    LnvTableSortJobCtx_ *ctx;
    LnvResult r;

    if (executor == NULL || cmp == NULL || on_done == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (count > LNV_LIST_MAX_ITEMS) return LNV_ERR_LIMIT_EXCEEDED;
    if (count > 0u && (indices == NULL || scratch == NULL)) return LNV_ERR_INVALID_ARGUMENT;

    ctx = (LnvTableSortJobCtx_ *)lnv_alloc(alloc, sizeof(LnvTableSortJobCtx_), LNV_ALIGNOF(LnvTableSortJobCtx_));
    if (ctx == NULL) return LNV_ERR_OUT_OF_MEMORY;
    ctx->job = lnv_job_make(lnv_wtb_sort_worker_, ctx, LNV_JOB_PRIORITY_NORMAL);
    ctx->alloc = alloc;
    ctx->indices = indices;
    ctx->scratch = scratch;
    ctx->count = count;
    ctx->cmp = cmp;
    ctx->cmp_user = cmp_user;
    ctx->cancel_epoch = cancel_epoch;
    ctx->expected_epoch = expected_epoch;
    ctx->on_done = on_done;
    ctx->done_user = done_user;

    r = lnv_job_submit(executor, group, &ctx->job, 1u);
    if (r != LNV_OK) {
        lnv_free(alloc, ctx, sizeof(LnvTableSortJobCtx_), LNV_ALIGNOF(LnvTableSortJobCtx_));
        return r;
    }
    return LNV_OK;
}

/* ==== Registration =========================================================================== */

/* The parts for screen readers are the headers, LNV_SCROLL_PART_ID and the place of the column, and the rows, from 1. */
static bool lnv_wtb_is_header_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t col_idx)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)n->widget_state;
    if (col_idx >= st->col_count || !lnv_wtb_show_header_(ui, n) || st->columns[col_idx].desc.hidden) return false;
    return st->columns[col_idx].title_len != 0u || st->columns[col_idx].desc.sortable;
}

static LnvResult lnv_wtb_header_info_(const LnvWidgetSelf *self, const LnvUiNode_ *n, uint32_t col_idx, LnvSemanticInfo *io_info)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)self->state;
    const LnvWtbColumn_ *col;
    uint32_t vis_col = 0u, ci;
    if (!lnv_wtb_is_header_(self->ui, n, col_idx)) return LNV_ERR_NOT_FOUND;
    col = &st->columns[col_idx];
    for (ci = 0u; ci <= col_idx; ++ci) {
        if (!st->columns[ci].desc.hidden) vis_col++;
    }
    io_info->base.role = LNV_ROLE_TABLE_HEADER;
    io_info->base.name = col->title_copy != NULL ? col->title_copy : "";
    io_info->col_index = vis_col;
    io_info->base.actions = LNV_SEM_ACTION_SCROLL_INTO_VIEW;
    if (col->desc.sortable) io_info->base.actions |= LNV_SEM_ACTION_CLICK;
    if (st->sort_dir != LNV_SORT_NONE && st->sort_col_id == col->desc.column_id) {
        io_info->base.value_text = lnv_ui_get_builtin_str_(self->ui, st->sort_dir == LNV_SORT_ASC ? LNV_UI_STR_SORTED_UP : LNV_UI_STR_SORTED_DOWN);
    }
    if (n->layout.has_arranged) {
        const LnvRect cr = lnv_w_content_rect_(n, lnv_node_window_bounds(self->ui, self->node));
        const float h = fmaxf(12.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f));
        const bool is_rtl = n->layout_cache.direction == 2u;
        double sx = 0.0;
        float x;
        uint32_t c;
        lnv_wtb_scroll_d_(self->ui, n, &sx, NULL);
        x = cr.x + lnv_wtb_first_col_x_(self->ui, n, cr.w, (float)sx);
        for (c = 0u; c < col_idx; ++c) if (!st->columns[c].desc.hidden) x += is_rtl ? -st->columns[c].desc.width_dip : st->columns[c].desc.width_dip;
        io_info->bounds_dip = lnv_rect(is_rtl ? x - col->desc.width_dip : x, cr.y, col->desc.width_dip, h);
    }
    return LNV_OK;
}

static uint32_t lnv_wtb_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    float row_h, hdr_h, body_h;
    double sy = 0.0;
    uint32_t first_row = 0u, last_row = 0u, count, i, emit, heads = 0u;
    if (st == NULL || n == NULL) return 0u;
    for (i = 0u; i < st->col_count; ++i) {
        if (!lnv_wtb_is_header_(self->ui, n, i)) continue;
        if (out_sub_ids != NULL && heads < max) out_sub_ids[heads] = LNV_SCROLL_PART_ID + i;
        heads += 1u;
    }
    if (st->row_count == 0u) return heads;
    row_h = fmaxf(8.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    hdr_h = lnv_wtb_show_header_(self->ui, n)
                ? fmaxf(12.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                : 0.0f;
    body_h = (st->last_body_h > 0.0f) ? st->last_body_h : fmaxf(0.0f, lnv_wtb_local_cr_(n).h - hdr_h);
    if (body_h <= 0.0f) body_h = 400.0f;
    lnv_wtb_scroll_d_(self->ui, n, NULL, &sy);
    lnv_wtb_row_range_(sy - (double)lnv_uiscroll_insets_(self->ui, n).top, body_h, row_h, st->row_count, &first_row, &last_row);
    count = (last_row > first_row) ? (last_row - first_row) : 0u;
    emit = heads < max ? max - heads : 0u;
    if (emit > count) emit = count;
    if (out_sub_ids != NULL) {
        for (i = 0u; i < emit; ++i) out_sub_ids[heads + i] = first_row + i + 1u;
    }
    return heads + count;
}

/* What is in the cells of the row, in the order of the columns. Without memory for all of it: as much as there is. */
static const char *lnv_wtb_row_name_(const LnvWidgetSelf *self, uint32_t row)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)self->state;
    uint32_t c, i;
    lnv_strbuf_clear(&st->row_name);
    for (c = 0u; c < st->col_count; ++c) {
        if (st->columns[c].desc.hidden) continue;
        for (i = 0u; i < st->pool_count; ++i) {
            const LnvWtbCellSlot_ *slot = &st->pool[i];
            if (!slot->in_use || !slot->bound_valid || slot->bound_row != row || slot->column_id != st->columns[c].desc.column_id) continue;
            (void)lnv_uisem_words_in_(self->ui, slot->node, &st->row_name);
            break;
        }
    }
    return lnv_strbuf_cstr(&st->row_name);
}

static LnvResult lnv_wtb_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t sel_mode;
    if (st == NULL || n == NULL || io_info == NULL) return LNV_ERR_STALE_HANDLE;
    sel_mode = lnv_wtb_selection_mode_(self->ui, n);
    if (sub_id == 0u) {
        LnvRect cr = lnv_wtb_local_cr_(n);
        double avail[2], total[2], max[2], sx = 0.0, sy = 0.0;
        uint32_t vis_cols = 0u, ci;
        lnv_wtb_extents_d_(self->ui, n, max, avail, total);
        lnv_wtb_scroll_d_(self->ui, n, &sx, &sy);
        for (ci = 0u; ci < st->col_count; ++ci) {
            if (!st->columns[ci].desc.hidden) vis_cols++;
        }
        io_info->set_size = st->row_count;
        io_info->row_count = st->row_count;
        io_info->col_count = vis_cols;
        if (sel_mode == 2u) io_info->flags |= LNV_SEM_FLAG_MULTISELECT;
        if (max[0] > 0.0 && cr.w > 0.0f) {
            double p = (sx / max[0]) * 100.0;
            double vp_p = (avail[0] / total[0]) * 100.0;
            if (p < 0.0) p = 0.0;
            if (p > 100.0) p = 100.0;
            if (vp_p < 0.0) vp_p = 0.0;
            if (vp_p > 100.0) vp_p = 100.0;
            io_info->scroll_h_percent = (float)p;
            io_info->scroll_h_view_percent = (float)vp_p;
            io_info->base.actions |= LNV_SEM_ACTION_SCROLL;
        } else {
            io_info->scroll_h_percent = -1.0f;
            io_info->scroll_h_view_percent = 100.0f;
        }
        if (max[1] > 0.0 && cr.h > 0.0f) {
            double p = (sy / max[1]) * 100.0;
            double vp_p = (avail[1] / total[1]) * 100.0;
            if (p < 0.0) p = 0.0;
            if (p > 100.0) p = 100.0;
            if (vp_p < 0.0) vp_p = 0.0;
            if (vp_p > 100.0) vp_p = 100.0;
            io_info->scroll_v_percent = (float)p;
            io_info->scroll_v_view_percent = (float)vp_p;
            io_info->base.actions |= LNV_SEM_ACTION_SCROLL;
        } else {
            io_info->scroll_v_percent = -1.0f;
            io_info->scroll_v_view_percent = 100.0f;
        }
        return LNV_OK;
    }
    if (sub_id >= LNV_SCROLL_PART_ID) return lnv_wtb_header_info_(self, n, sub_id - LNV_SCROLL_PART_ID, io_info);
    {
        uint32_t row_idx = sub_id - 1u;
        uint64_t key, dummy = 0ull;
        if (row_idx >= st->row_count) return LNV_ERR_NOT_FOUND;
        key = lnv_wtb_row_key_(st->model, row_idx);
        io_info->base.role = LNV_ROLE_TABLE_ROW;
        io_info->base.name = lnv_wtb_row_name_(self, row_idx);
        n = lnv_ui_get_node_(self->ui, self->node);         /* a cell has been asked, and may have made nodes */
        if (n == NULL) return LNV_ERR_STALE_HANDLE;
        io_info->set_size = st->row_count;
        io_info->pos_in_set = row_idx + 1u;
        io_info->row_index = row_idx + 1u;
        io_info->base.states = LNV_SEM_STATE_FOCUSABLE;
        io_info->base.actions = LNV_SEM_ACTION_SCROLL_INTO_VIEW;
        if (lnv_hashmap_u64_get(&st->selected_keys, key, &dummy)) {
            io_info->base.states |= LNV_SEM_STATE_SELECTED;
        }
        if (row_idx == st->primary_selected && (n->states & LNV_STATE_FOCUSED) != 0u) {
            io_info->base.states |= LNV_SEM_STATE_FOCUSED;
        }
        if (sel_mode != 0u) {
            io_info->base.actions |= LNV_SEM_ACTION_SELECT | LNV_SEM_ACTION_CLICK;
            if (sel_mode == 2u) io_info->base.actions |= LNV_SEM_ACTION_DESELECT;
        }
        if (lnv_uiev_can_reorder_(self->ui, n)) {
            io_info->base.actions |= LNV_SEM_ACTION_MOVE_BACKWARD | LNV_SEM_ACTION_MOVE_FORWARD;
        }
        if (n->layout.has_arranged) {
            LnvRect cr = lnv_w_content_rect_(n, lnv_node_window_bounds(self->ui, self->node));
            float row_h = fmaxf(8.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
            float hdr_h = lnv_wtb_show_header_(self->ui, n)
                              ? fmaxf(12.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                              : 0.0f;
            double sy = 0.0;
            float lead_h = lnv_uiscroll_insets_(self->ui, n).top;
            lnv_wtb_scroll_d_(self->ui, n, NULL, &sy);
            io_info->bounds_dip = lnv_rect(cr.x, cr.y + hdr_h + lead_h + (float)((double)row_idx * (double)row_h - sy), cr.w, row_h);
        }
    }
    return LNV_OK;
}

static LnvResult lnv_wtb_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t row_idx, sel_mode;
    if (st == NULL || n == NULL) return LNV_ERR_STALE_HANDLE;
    if ((n->states & LNV_STATE_DISABLED) != 0u) return LNV_ERR_PRECONDITION;
    if (sub_id == 0u) {
        if (action == LNV_SEM_ACTION_SCROLL) {
            double next_x = 0.0, next_y = 0.0, max[2];
            lnv_wtb_scroll_d_(self->ui, n, &next_x, &next_y);
            lnv_wtb_max_scroll_d_(self->ui, n, max);
            if (arg == NULL || arg->type != LNV_VALUE_POINT || !isfinite(arg->u.vec2.x) || !isfinite(arg->u.vec2.y)) {
                return LNV_ERR_INVALID_ARGUMENT;
            }
            if (arg->u.vec2.x >= 0.0f) {
                double pct = arg->u.vec2.x > 100.0f ? 100.0 : (double)arg->u.vec2.x;
                next_x = (pct * 0.01) * max[0];
            }
            if (arg->u.vec2.y >= 0.0f) {
                double pct = arg->u.vec2.y > 100.0f ? 100.0 : (double)arg->u.vec2.y;
                next_y = (pct * 0.01) * max[1];
            }
            lnv_wtb_set_scroll_(self->ui, self->node, n, next_x, next_y);
            return LNV_OK;
        }
        return LNV_ERR_UNSUPPORTED;
    }
    if (sub_id >= LNV_SCROLL_PART_ID) {
        const uint32_t col_idx = sub_id - LNV_SCROLL_PART_ID;
        LnvResult r;
        if (!lnv_wtb_is_header_(self->ui, n, col_idx)) return LNV_ERR_NOT_FOUND;
        if (action == LNV_SEM_ACTION_SCROLL_INTO_VIEW) {
            lnv_wtb_ensure_col_visible_(self->ui, self->node, st, n, col_idx);
            return LNV_OK;
        }
        if (action != LNV_SEM_ACTION_CLICK) return LNV_ERR_UNSUPPORTED;
        r = lnv_wtb_sort_by_(self->ui, self->node, st, col_idx);
        return r != LNV_OK || lnv_ui_get_node_(self->ui, self->node) != NULL ? r : LNV_ERR_STALE_HANDLE;
    }
    row_idx = sub_id - 1u;
    if (row_idx >= st->row_count) return LNV_ERR_NOT_FOUND;
    if (action == LNV_SEM_ACTION_SCROLL_INTO_VIEW) {
        lnv_wtb_ensure_row_visible_(self->ui, self->node, st, n, row_idx);
        return lnv_ui_get_node_(self->ui, self->node) != NULL ? LNV_OK : LNV_ERR_STALE_HANDLE;
    }
    if (action == LNV_SEM_ACTION_MOVE_BACKWARD || action == LNV_SEM_ACTION_MOVE_FORWARD) {
        return lnv_uiev_reorder_action_(self->ui, n, row_idx, action);
    }
    sel_mode = lnv_wtb_selection_mode_(self->ui, n);
    if (action == LNV_SEM_ACTION_SELECT || action == LNV_SEM_ACTION_CLICK) {
        LnvResult r;
        if (sel_mode == 0u) return LNV_ERR_UNSUPPORTED;
        r = lnv_wtb_select_range_(self->ui, self->node, st, row_idx, row_idx, row_idx);
        return r != LNV_OK || lnv_ui_get_node_(self->ui, self->node) != NULL ? r : LNV_ERR_STALE_HANDLE;
    }
    if (action == LNV_SEM_ACTION_DESELECT) {
        uint64_t key, dummy = 0ull;
        if (sel_mode != 2u) return LNV_ERR_UNSUPPORTED;
        key = lnv_wtb_row_key_(st->model, row_idx);
        if (lnv_hashmap_u64_remove(&st->selected_keys, key, &dummy)) {
            if (st->primary_key == key) {
                st->primary_selected = LNV_LIST_NO_INDEX;
                st->primary_key = 0ull;
            }
            lnv_wtb_emit_selection_change_(self->ui, self->node, st);
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node,
                                           LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
        }
        return lnv_ui_get_node_(self->ui, self->node) != NULL ? LNV_OK : LNV_ERR_STALE_HANDLE;
    }
    return LNV_ERR_UNSUPPORTED;
}

static uint32_t lnv_wtb_sem_focused_sub_(const LnvWidgetSelf *self)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)self->state;
    if (st == NULL || st->primary_selected == LNV_LIST_NO_INDEX || st->primary_selected >= st->row_count) return 0u;
    return st->primary_selected + 1u;
}

static uint32_t lnv_wtb_sem_hit_test_sub_(const LnvWidgetSelf *self, LnvVec2 local_point)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect cr;
    float hdr_h, row_h;
    double sx = 0.0, sy = 0.0, raw;
    if (st == NULL || n == NULL) return 0u;
    if (!isfinite(local_point.x) || !isfinite(local_point.y)) return 0u;
    cr = lnv_wtb_local_cr_(n);
    if (local_point.x < cr.x || local_point.x >= cr.x + cr.w ||
        local_point.y < cr.y || local_point.y >= cr.y + cr.h) {
        return 0u;
    }
    lnv_wtb_scroll_d_(self->ui, n, &sx, &sy);
    hdr_h = lnv_wtb_show_header_(self->ui, n)
                ? fmaxf(12.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                : 0.0f;
    if (local_point.y < cr.y + hdr_h) {
        const uint32_t col_idx = lnv_wtb_hit_col_at_x_(self->ui, n, lnv_vec2((float)sx, (float)sy), local_point.x, st->col_count, st->col_count);
        return lnv_wtb_is_header_(self->ui, n, col_idx) ? LNV_SCROLL_PART_ID + col_idx : 0u;
    }
    if (st->row_count == 0u) return 0u;
    row_h = fmaxf(8.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    raw = floor(((double)(local_point.y - (cr.y + hdr_h)) - (double)lnv_uiscroll_insets_(self->ui, n).top + sy) /
                (double)row_h);
    if (!isfinite(raw) || raw < 0.0 || raw >= (double)st->row_count) return 0u;
    return (uint32_t)raw + 1u;
}

/* ==== Rows for ui_reorder.c ================================================================== */

static double lnv_wtb_rows_top_d_(const LnvUi *ui, const LnvUiNode_ *n) /* of row 0 */
{
    double sy = 0.0;
    float hdr_h = lnv_wtb_show_header_(ui, n) ? fmaxf(12.0f, lnv_wtb_float_prop_(ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f)) : 0.0f;
    lnv_wtb_scroll_d_(ui, n, NULL, &sy);
    return (double)lnv_wtb_local_cr_(n).y + (double)hdr_h + (double)lnv_uiscroll_insets_(ui, n).top - sy;
}

static void lnv_wtb_rows_info_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiRows_ *out)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)n->widget_state;
    LnvRect cr = lnv_wtb_local_cr_(n);
    float hdr_h = lnv_wtb_show_header_(ui, n) ? fmaxf(12.0f, lnv_wtb_float_prop_(ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f)) : 0.0f;
    out->model = st->model;
    out->count = st->row_count;
    out->ahead = st->taking_in > 0u;
    out->across = 1u;
    out->mode = lnv_wtb_selection_mode_(ui, n);
    out->focused = st->primary_selected;
    out->area = lnv_rect(cr.x, cr.y + hdr_h, fmaxf(0.0f, cr.w - (st->sb_v_visible ? st->bar_space : 0.0f)), st->last_body_h);
}

static LnvResult lnv_wtb_rows_selected_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec *out)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)n->widget_state;
    const LnvListModel *model = st->model;
    size_t cursor = 0u;
    uint64_t k = 0ull, v = 0ull;
    uint32_t row;
    LnvUiListRange_ one;
    LnvResult r = LNV_OK;
    (void)ui;
    if (model == NULL) return LNV_OK;
    if (model->vtbl->item_key != NULL && model->vtbl->index_of_key == NULL) {
        for (row = 0u; r == LNV_OK && row < st->row_count; ++row) { /* there is no other way to find them */
            one.start = one.end = row;
            if (lnv_hashmap_u64_get(&st->selected_keys, model->vtbl->item_key(model, row), &v)) r = lnv_vec_push(out, &one);
        }
        return r;
    }
    while (r == LNV_OK && st->model == model && lnv_hashmap_u64_next(&st->selected_keys, &cursor, &k, &v)) {
        row = model->vtbl->item_key != NULL ? model->vtbl->index_of_key(model, k) : (uint32_t)(k - 1ull);
        one.start = one.end = row;
        if (row < st->row_count) r = lnv_vec_push(out, &one);
    }
    return r;
}

static bool lnv_wtb_rows_is_selected_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)n->widget_state;
    uint64_t v = 0ull;
    (void)ui;
    return st->model != NULL && lnv_hashmap_u64_get(&st->selected_keys, lnv_wtb_row_key_(st->model, row), &v);
}

static uint32_t lnv_wtb_rows_at_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 point)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)n->widget_state;
    float row_h = fmaxf(8.0f, lnv_wtb_float_prop_(ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    double raw = floor(((double)point.y - lnv_wtb_rows_top_d_(ui, n)) / (double)row_h);
    if (raw < 0.0) raw = 0.0;
    return raw < (double)st->row_count ? (uint32_t)raw : st->row_count;
}

static uint32_t lnv_wtb_rows_of_node_(const LnvUi *ui, const LnvUiNode_ *n, LnvNode node)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)n->widget_state;
    const LnvUiNode_ *c;
    uint32_t guard = 0u, i;
    while ((c = lnv_ui_get_node_(ui, node)) != NULL && c->parent.id != n->self_handle.id && guard++ <= LNV_UI_MAX_DEPTH) {
        node = c->parent;
    }
    for (i = 0u; i < st->pool_count; ++i) {
        if (st->pool[i].in_use && st->pool[i].node.id == node.id) return st->pool[i].bound_row;
    }
    return LNV_LIST_NO_INDEX;
}

static LnvRect lnv_wtb_rows_rect_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row)
{
    LnvRect cr = lnv_wtb_local_cr_(n);
    float row_h = fmaxf(8.0f, lnv_wtb_float_prop_(ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    return lnv_rect(cr.x, (float)(lnv_wtb_rows_top_d_(ui, n) + (double)row * (double)row_h), cr.w, row_h);
}

static void lnv_wtb_rows_show_(LnvUi *ui, LnvNode table_view, uint32_t row)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, table_view);
    if (n != NULL) lnv_wtb_ensure_row_visible_(ui, table_view, (LnvUiTableViewState_ *)n->widget_state, n, row);
}

/* The first columns, as many as there is room for. */
static LnvResult lnv_wtb_rows_make_(LnvUi *ui, LnvNode table_view, uint32_t row, float width, LnvVec *out, LnvVec2 *out_size)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, table_view);
    LnvUiTableViewState_ *st = n != NULL ? (LnvUiTableViewState_ *)n->widget_state : NULL;
    float row_h, x = 0.0f;
    bool rtl;
    uint32_t c;
    size_t i, had = out->count;
    LnvResult r = LNV_OK;
    if (st == NULL || !st->has_delegate || st->delegate.create_cell == NULL || row >= st->row_count) return LNV_ERR_PRECONDITION;
    row_h = fmaxf(8.0f, lnv_wtb_float_prop_(ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    rtl = n->layout_cache.direction == 2u;
    width = fminf(width, lnv_wtb_total_col_width_(st));
    for (c = 0u; r == LNV_OK && x < width; ++c) {
        LnvUiRowPart_ part;
        float w, pad;
        uint64_t ver = st->struct_version;
        memset(&part, 0, sizeof(part));
        if (c >= st->col_count) break;
        if (st->columns[c].desc.hidden) continue;
        w = fminf(st->columns[c].desc.width_dip, width - x);
        pad = fminf(8.0f, w * 0.25f);
        part.tag = st->columns[c].desc.column_id;
        part.rect = lnv_rect(x + pad, 0.0f, fmaxf(0.0f, w - pad * 2.0f), row_h);
        x += w;
        r = lnv_vec_reserve(out, out->count + 1u);
        if (r == LNV_OK) r = st->delegate.create_cell(ui, (uint32_t)part.tag, st->delegate.user, &part.node);
        if (r != LNV_OK || part.node.id == 0u) break;
        n = lnv_ui_get_node_(ui, table_view);
        if (n != NULL) st = (LnvUiTableViewState_ *)n->widget_state;
        if (n == NULL || st->struct_version != ver || row >= st->row_count) { /* the next update tries again */
            (void)lnv_node_destroy(ui, part.node); /* another delegate, which there can be now, must not get it back */
            return n == NULL ? LNV_ERR_STALE_HANDLE : LNV_ERR_PRECONDITION;
        }
        (void)lnv_vec_push(out, &part);
        if (st->delegate.bind_cell != NULL) st->delegate.bind_cell(ui, part.node, st->model, row, (uint32_t)part.tag, st->delegate.user);
        n = lnv_ui_get_node_(ui, table_view);
        if (n == NULL) return LNV_ERR_STALE_HANDLE;
        st = (LnvUiTableViewState_ *)n->widget_state;
        if (st->struct_version != ver) return LNV_ERR_PRECONDITION;
    }
    for (i = had; rtl && i < out->count; ++i) {
        LnvUiRowPart_ *part = LNV_VEC_AT(out, LnvUiRowPart_, i);
        part->rect.x = x - part->rect.x - part->rect.w;
    }
    *out_size = lnv_vec2(x, row_h);
    return r;
}

static void lnv_wtb_rows_unmake_(LnvUi *ui, LnvNode table_view, const LnvUiRowPart_ *part)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, table_view);
    LnvUiTableViewState_ *st = n != NULL ? (LnvUiTableViewState_ *)n->widget_state : NULL;
    if (st != NULL && st->has_delegate && st->delegate.unbind_cell != NULL) {
        st->unbinding++;
        st->delegate.unbind_cell(ui, part->node, (uint32_t)part->tag, st->delegate.user);
        if (lnv_ui_get_node_(ui, table_view) != NULL) st->unbinding--;
    }
    (void)lnv_node_destroy(ui, part->node);
}

const LnvUiRowsHooks_ lnv_uidrag_rows_table_view_ = {
    lnv_wtb_rows_info_, lnv_wtb_rows_selected_, lnv_wtb_rows_is_selected_, lnv_wtb_rows_at_, lnv_wtb_rows_of_node_,
    lnv_wtb_rows_rect_, lnv_wtb_rows_show_,     lnv_wtb_rows_make_,        lnv_wtb_rows_unmake_,
    NULL, NULL, NULL, NULL, NULL, NULL
};

static void lnv_wtb_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL || prop != LNV_PROP_SCROLL_OFFSET) return;
    if (st->syncing_scroll_prop) {
        st->syncing_scroll_prop = false;
        return;
    }
    {
        LnvVec2 p = lnv_wtb_scroll_offset_prop_(self->ui, n);
        /* Keep double precision when a binding echoes back the rounded float written by set_scroll_ (KI-051). */
        if (p.x != (float)st->scroll_x_d) st->scroll_x_d = (double)p.x;
        if (p.y != (float)st->scroll_y_d) st->scroll_y_d = (double)p.y;
    }
}

static const LnvUiCallbacksSem_ lnv_cb_table_view_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wtb_init_, lnv_wtb_fini_, lnv_wtb_measure_, lnv_wtb_arrange_, lnv_wtb_draw_,
    lnv_wtb_event_, lnv_wtb_semantics_, lnv_wtb_prop_changed_, NULL,
    lnv_wtb_sem_virtual_children_, lnv_wtb_sem_info_, lnv_wtb_sem_action_,
    lnv_wtb_sem_focused_sub_, lnv_wtb_sem_hit_test_sub_
};

static LnvSystemCursor lnv_wtb_cursor_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiTableViewState_ *st = (const LnvUiTableViewState_ *)n->widget_state;
    LNV_UNUSED(ui);
    return st->resizing || (st->over_edge && !st->hdr_dragging) ? LNV_CURSOR_RESIZE_EW : LNV_CURSOR_DEFAULT;
}

static const LnvUiClassHooks_ lnv_hooks_table_view_ = {true, lnv_wtb_child_area_, NULL, lnv_wtb_cursor_,
                                                        lnv_wtb_scroll_range_, lnv_wtb_scroll_by_,
                                                        NULL, lnv_wtb_scroll_bars_, NULL, NULL, NULL, NULL, NULL, NULL,
                                                        lnv_wtb_draw_more_, NULL};

/* The columns can be moved and resized at the header. */
static bool lnv_wtb_touch_part_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out)
{
    LnvRect cr = lnv_wtb_local_cr_(n), body;
    if (lnv_wtb_child_area_(ui, n, &body) && at.x >= cr.x && at.x < cr.x + cr.w && at.y >= cr.y && at.y < body.y) {
        out->axes = LNV_UITOUCH_X_;
    }
    return true;
}

static bool lnv_wtb_child_sem_info_(const LnvUi *ui, const LnvUiNode_ *tv_node, LnvNode cell_node,
                                    LnvSemanticInfo *io_info)
{
    const LnvUiTableViewState_ *st =
        (const LnvUiTableViewState_ *)lnv_ui_builtin_state_(ui, tv_node, LNV_WIDGET_TABLE_VIEW);
    uint32_t i, c, vis_col;
    if (st == NULL) return false;
    for (i = 0u; i < st->pool_count; ++i) {
        const LnvWtbCellSlot_ *slot = &st->pool[i];
        if (!slot->in_use || !slot->bound_valid || slot->node.id != cell_node.id) continue;
        vis_col = 0u;
        for (c = 0u; c < st->col_count; ++c) {
            if (st->columns[c].desc.hidden) continue;
            vis_col++;
            if (st->columns[c].desc.column_id == slot->column_id) {
                io_info->row_index = slot->bound_row + 1u;
                io_info->col_index = vis_col;
                io_info->base.actions |= LNV_SEM_ACTION_SCROLL_INTO_VIEW;
                return true;
            }
        }
        return false;
    }
    return false;
}

static LnvResult lnv_wtb_child_sem_action_(LnvUi *ui, LnvNode tv_handle, LnvNode cell_node, uint32_t action,
                                           const LnvValue *arg)
{
    const LnvUiNode_ *tv_node;
    LnvUiTableViewState_ *st;
    uint32_t i, c;
    LNV_UNUSED(arg);
    if (action != LNV_SEM_ACTION_SCROLL_INTO_VIEW) return LNV_ERR_UNSUPPORTED;
    tv_node = lnv_ui_get_node_(ui, tv_handle);
    st = tv_node != NULL ? (LnvUiTableViewState_ *)lnv_ui_builtin_state_(ui, tv_node, LNV_WIDGET_TABLE_VIEW) : NULL;
    if (st == NULL) return LNV_ERR_UNSUPPORTED;
    for (i = 0u; i < st->pool_count; ++i) {
        const LnvWtbCellSlot_ *slot = &st->pool[i];
        if (!slot->in_use || !slot->bound_valid || slot->node.id != cell_node.id) continue;
        for (c = 0u; c < st->col_count; ++c) {
            if (!st->columns[c].desc.hidden && st->columns[c].desc.column_id == slot->column_id) {
                uint32_t row = slot->bound_row;
                lnv_wtb_ensure_row_visible_(ui, tv_handle, st, tv_node, row);
                tv_node = lnv_ui_get_node_(ui, tv_handle);
                if (tv_node == NULL) return LNV_ERR_STALE_HANDLE;
                st = (LnvUiTableViewState_ *)lnv_ui_builtin_state_(ui, tv_node, LNV_WIDGET_TABLE_VIEW);
                if (st != NULL && c < st->col_count) lnv_wtb_ensure_col_visible_(ui, tv_handle, st, tv_node, c);
                return lnv_ui_get_node_(ui, tv_handle) != NULL ? LNV_OK : LNV_ERR_STALE_HANDLE;
            }
        }
        break;
    }
    return LNV_ERR_UNSUPPORTED;
}

static const LnvUiChildSemHooks_ lnv_child_sem_table_view_ = {lnv_wtb_child_sem_info_, lnv_wtb_child_sem_action_};

LnvResult lnv_ui_register_widget_table_view(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_table_view_, &lnv_cb_table_view_,
                                             sizeof(LnvUiTableViewState_),
                                             LNV_ALIGNOF(LnvUiTableViewState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_TABLE_VIEW, &lnv_hooks_table_view_);
    if (r == LNV_OK) lnv_uireg_set_touch_part_(ui, LNV_WIDGET_TABLE_VIEW, lnv_wtb_touch_part_);
    if (r == LNV_OK) lnv_uireg_set_child_sem_(ui, LNV_WIDGET_TABLE_VIEW, &lnv_child_sem_table_view_);
    return r;
}
