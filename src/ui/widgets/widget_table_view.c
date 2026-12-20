/*
 * Lunivect UI Pro - Virtualized TableView widget (1M+ rows, sticky headers, column resize,
 * non-blocking background column sorting with epoch cancellation; T5-UI-06, RFC-0023 §2.5).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <string.h>

#define LNV_WTB_MAX_COLUMNS 256u
#define LNV_WTB_MAX_TITLE_BYTES 1024u
#define LNV_WTB_RESIZE_HIT_HALF_DIP 4.0f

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
    uint32_t bound_row;
} LnvWtbCellSlot_;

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

    /* Non-blocking sort state. */
    uint32_t sort_col_id;
    LnvSortDirection sort_dir;
    uint64_t sort_epoch;
    uint64_t committed_epoch;
    bool sort_pending;

    /* Column resize drag state & hover state. */
    bool resizing;
    uint32_t resize_col_idx;
    float resize_start_x;
    float resize_start_w;
    int32_t hovered_row;
    int32_t hovered_col;

    /* Recycled cell pool (sized only to visible rows * visible columns). */
    LnvWtbCellSlot_ *pool;
    uint32_t pool_count;
    uint32_t pool_cap;

    uint64_t struct_version;
    uint8_t last_focus_ring_mode; /* 0=none, 1=row, 2=outer (for deterministic focus-ring tests) */
    LnvNode self_node;
    LnvUi *self_ui;
} LnvUiTableViewState_;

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
    if (n->widget_id != LNV_WIDGET_TABLE_VIEW) return LNV_ERR_INVALID_ARGUMENT;
    st = (LnvUiTableViewState_ *)n->widget_state;
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (out_st != NULL) *out_st = st;
    if (out_n != NULL) *out_n = n;
    return LNV_OK;
}

static uint64_t lnv_wtb_row_key_(const LnvListModel *model, uint32_t row_index)
{
    if (model != NULL && model->vtbl != NULL && model->vtbl->item_key != NULL) {
        return model->vtbl->item_key(model, row_index);
    }
    return (uint64_t)row_index + 1ull;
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

static LnvVec2 lnv_wtb_scroll_offset_(const LnvUi *ui, const LnvUiNode_ *n)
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

static bool lnv_wtb_unbind_all_pool_(LnvUi *ui, LnvUiTableViewState_ *st)
{
    uint32_t i;
    LnvNode self_h = st->self_node;
    bool was_live = (lnv_ui_get_node_(ui, self_h) != NULL);
    uint32_t saved_lay = ui->in_layout_depth;
    ui->in_layout_depth = 0u;
    for (i = 0u; i < st->pool_count; ++i) {
        if (st->pool[i].in_use) {
            LnvNode cn_h = st->pool[i].node;
            uint32_t col_id = st->pool[i].column_id;
            st->pool[i].in_use = false;
            st->pool[i].bound_row = LNV_LIST_NO_INDEX;
            if (st->has_delegate && st->delegate.unbind_cell != NULL) {
                st->delegate.unbind_cell(ui, cn_h, col_id, st->delegate.user);
                if (was_live) {
                    const LnvUiNode_ *sn = lnv_ui_get_node_(ui, self_h);
                    if (sn == NULL || sn->widget_state == NULL) {
                        ui->in_layout_depth = saved_lay;
                        return false;
                    }
                    st = (LnvUiTableViewState_ *)sn->widget_state;
                }
            }
            if (lnv_ui_get_node_(ui, cn_h) != NULL) {
                (void)lnv_node_set_enum(ui, cn_h, LNV_PROP_VISIBILITY, 2u);
            }
        }
    }
    ui->in_layout_depth = saved_lay;
    return true;
}

static void lnv_wtb_clear_pool_(LnvUi *ui, LnvUiTableViewState_ *st)
{
    uint32_t i;
    LnvNode self_h = st->self_node;
    bool was_live = (lnv_ui_get_node_(ui, self_h) != NULL);
    if (!lnv_wtb_unbind_all_pool_(ui, st)) return;
    if (was_live) {
        const LnvUiNode_ *sn = lnv_ui_get_node_(ui, self_h);
        if (sn == NULL || sn->widget_state == NULL) return;
        st = (LnvUiTableViewState_ *)sn->widget_state;
    }
    for (i = 0u; i < st->pool_count; ++i) {
        if (st->pool[i].node.id != 0u) {
            lnv_uitree_detach_internal_(ui, st->pool[i].node);
            (void)lnv_node_destroy(ui, st->pool[i].node);
        }
    }
    if (st->pool != NULL) {
        lnv_free(ui->alloc, st->pool, (size_t)st->pool_cap * sizeof(LnvWtbCellSlot_), LNV_ALIGNOF(LnvWtbCellSlot_));
        st->pool = NULL;
    }
    st->pool_count = 0u;
    st->pool_cap = 0u;
}

static LnvNode lnv_wtb_acquire_cell_(LnvUi *ui, LnvUiTableViewState_ *st, uint32_t col_id, uint32_t row_index,
                                     uint64_t expected_ver)
{
    uint32_t i;
    LnvNode created = {0u};
    LnvNode self_h = st->self_node;
    uint32_t saved_lay = ui->in_layout_depth;
    ui->in_layout_depth = 0u;
    for (i = 0u; i < st->pool_count; ++i) {
        if (!st->pool[i].in_use && st->pool[i].column_id == col_id) {
            st->pool[i].in_use = true;
            st->pool[i].bound_row = row_index;
            (void)lnv_node_set_enum(ui, st->pool[i].node, LNV_PROP_VISIBILITY, 0u);
            ui->in_layout_depth = saved_lay;
            return st->pool[i].node;
        }
    }
    if (!st->has_delegate || st->delegate.create_cell == NULL) {
        ui->in_layout_depth = saved_lay;
        return created;
    }
    if (st->delegate.create_cell(ui, col_id, st->delegate.user, &created) != LNV_OK || created.id == 0u) {
        LnvNode empty = {0u};
        ui->in_layout_depth = saved_lay;
        return empty;
    }
    /* Re-validate widget liveness and structural version after create_cell callback (KI-179). */
    {
        const LnvUiNode_ *sn = lnv_ui_get_node_(ui, self_h);
        if (sn == NULL || sn->widget_state == NULL) {
            LnvNode empty = {0u};
            if (lnv_ui_get_node_(ui, created) != NULL) (void)lnv_node_destroy(ui, created);
            ui->in_layout_depth = saved_lay;
            return empty;
        }
        st = (LnvUiTableViewState_ *)sn->widget_state;
        if (st->struct_version != expected_ver) {
            LnvNode empty = {0u};
            if (lnv_ui_get_node_(ui, created) != NULL) (void)lnv_node_destroy(ui, created);
            ui->in_layout_depth = saved_lay;
            return empty;
        }
    }
    if (lnv_uitree_attach_internal_(ui, self_h, created) != LNV_OK) {
        LnvNode empty = {0u};
        (void)lnv_node_destroy(ui, created);
        ui->in_layout_depth = saved_lay;
        return empty;
    }
    if (st->pool_count == st->pool_cap) {
        uint32_t ncap = (st->pool_cap == 0u) ? 64u : st->pool_cap * 2u;
        LnvWtbCellSlot_ *np = (LnvWtbCellSlot_ *)lnv_realloc(
            ui->alloc, st->pool, (size_t)st->pool_cap * sizeof(LnvWtbCellSlot_),
            (size_t)ncap * sizeof(LnvWtbCellSlot_), LNV_ALIGNOF(LnvWtbCellSlot_));
        if (np == NULL) {
            LnvNode empty = {0u};
            (void)lnv_node_destroy(ui, created);
            ui->in_layout_depth = saved_lay;
            return empty;
        }
        st->pool = np;
        st->pool_cap = ncap;
    }
    st->pool[st->pool_count].column_id = col_id;
    st->pool[st->pool_count].node = created;
    st->pool[st->pool_count].in_use = true;
    st->pool[st->pool_count].bound_row = row_index;
    st->pool_count++;
    (void)lnv_node_set_enum(ui, created, LNV_PROP_VISIBILITY, 0u);
    ui->in_layout_depth = saved_lay;
    return created;
}

static void lnv_wtb_remap_selection_on_reset_(LnvUiTableViewState_ *st)
{
    size_t cursor = 0u;
    uint64_t k = 0ull, v = 0ull;
    uint32_t first_found = LNV_LIST_NO_INDEX;

    if (st->model == NULL || st->model->vtbl == NULL || st->model->vtbl->index_of_key == NULL) {
        lnv_hashmap_u64_clear(&st->selected_keys);
        st->primary_selected = LNV_LIST_NO_INDEX;
        return;
    }

    if (st->primary_selected != LNV_LIST_NO_INDEX) {
        /* Try to preserve primary_selected via stored keys. */
        uint64_t kept_primary = LNV_LIST_NO_INDEX;
        while (lnv_hashmap_u64_next(&st->selected_keys, &cursor, &k, &v)) {
            uint32_t idx = st->model->vtbl->index_of_key(st->model, k);
            if (idx < st->row_count) {
                if (first_found == LNV_LIST_NO_INDEX) first_found = idx;
                if (v == 2ull) kept_primary = idx;
            }
        }
        st->primary_selected = (kept_primary != LNV_LIST_NO_INDEX) ? (uint32_t)kept_primary : first_found;
    }
}

static void lnv_wtb_on_model_changed_(void *user, const LnvListChange *change)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)user;
    LnvUiNode_ *n;
    if (st == NULL || st->self_ui == NULL) return;
    st->struct_version++;
    st->row_count = lnv_wtb_model_count_(st->model);
    if (change == NULL || change->kind == LNV_LIST_CHANGE_RESET) {
        lnv_wtb_remap_selection_on_reset_(st);
    } else if (change->kind == LNV_LIST_CHANGE_REMOVE) {
        if (st->primary_selected >= st->row_count) {
            st->primary_selected = (st->row_count > 0u) ? (st->row_count - 1u) : LNV_LIST_NO_INDEX;
        }
    }
    n = lnv_ui_get_node_(st->self_ui, st->self_node);
    if (n != NULL) {
        lnv_ui_mark_node_dirty_(st->self_ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    }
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
    st->hovered_row = -1;
    st->hovered_col = -1;
    lnv_hashmap_u64_init(&st->selected_keys, self->ui->alloc);
    return LNV_OK;
}

static void lnv_wtb_fini_(const LnvWidgetSelf *self)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)self->state;
    if (st == NULL) return;
    if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->unsubscribe != NULL &&
        st->model_token != 0ull) {
        st->model->vtbl->unsubscribe(st->model, st->model_token);
        st->model_token = 0ull;
    }
    lnv_wtb_clear_pool_(self->ui, st);
    lnv_wtb_free_columns_(self->ui, st);
    lnv_hashmap_u64_destroy(&st->selected_keys);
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
    LnvMeasureResult m;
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
    float row_h, hdr_h, body_y, body_h;
    LnvVec2 scroll;
    uint32_t first_row, last_row, r, c;
    uint64_t ver0;
    if (st == NULL || n == NULL) return;

    if (!lnv_wtb_unbind_all_pool_(self->ui, st)) return;
    n = lnv_ui_get_node_(self->ui, self->node);
    if (n == NULL || n->widget_state == NULL) return;
    st = (LnvUiTableViewState_ *)n->widget_state;
    if (st->row_count == 0u || st->col_count == 0u || st->columns == NULL ||
        !st->has_delegate || st->delegate.create_cell == NULL) {
        return;
    }
    ver0 = st->struct_version;

    row_h = fmaxf(8.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    hdr_h = lnv_wtb_show_header_(self->ui, n)
                ? fmaxf(12.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                : 0.0f;
    body_y = content_rect.y + hdr_h;
    body_h = fmaxf(0.0f, content_rect.h - hdr_h);
    scroll = lnv_wtb_scroll_offset_(self->ui, n);

    first_row = (uint32_t)floorf(scroll.y / row_h);
    last_row = (uint32_t)ceilf((scroll.y + body_h) / row_h) + 1u;
    if (first_row > st->row_count) first_row = st->row_count;
    if (last_row > st->row_count) last_row = st->row_count;

    for (r = first_row; r < last_row; ++r) {
        bool is_rtl;
        float col_x, row_y;
        n = lnv_ui_get_node_(self->ui, self->node);
        if (n == NULL || n->widget_state == NULL) return;
        st = (LnvUiTableViewState_ *)n->widget_state;
        if (st->struct_version != ver0 || st->columns == NULL || r >= st->row_count) {
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            return;
        }
        is_rtl = (n->layout_cache.direction == 2u);
        col_x = is_rtl ? (content_rect.x + content_rect.w + scroll.x) : (content_rect.x - scroll.x);
        row_y = body_y + (float)r * row_h - scroll.y;
        for (c = 0u; c < st->col_count; ++c) {
            float cw, cx;
            uint32_t col_id, align;
            LnvNode cell;
            if (st->columns[c].desc.hidden) continue;
            cw = st->columns[c].desc.width_dip;
            col_id = st->columns[c].desc.column_id;
            align = (uint32_t)st->columns[c].desc.align;
            cx = is_rtl ? (col_x - cw) : col_x;
            if (cx + cw >= content_rect.x && cx <= content_rect.x + content_rect.w) {
                cell = lnv_wtb_acquire_cell_(self->ui, st, col_id, r, ver0);
                n = lnv_ui_get_node_(self->ui, self->node);
                if (n == NULL || n->widget_state == NULL) return;
                st = (LnvUiTableViewState_ *)n->widget_state;
                if (st->struct_version != ver0 || st->columns == NULL || c >= st->col_count || r >= st->row_count) {
                    lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
                    return;
                }
                if (cell.id != 0u) {
                    LnvUiNode_ *cn = lnv_ui_get_node_(self->ui, cell);
                    if (cn != NULL && st->delegate.bind_cell != NULL) {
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
                    if (cn != NULL && (cn->dirty & (LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_INHERIT)) != 0u) {
                        (void)lnv_uistyle_reconcile_node_ext_(self->ui, cell);
                        cn = lnv_ui_get_node_(self->ui, cell);
                    }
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
                            if (is_rtl) {
                                LnvConstraints tight_c = {0.0f, cell_w, 0.0f, row_h};
                                cn = lnv_ui_get_node_(self->ui, cell);
                                if (cn != NULL) (void)lnv_uilay_measure_node_ext_(self->ui, cn, tight_c);
                            }
                            if (align == LNV_TEXT_ALIGN_CENTER) {
                                inner_x = cx + cell_pad + floorf((inner_w - cell_w) * 0.5f);
                            } else if (align_right) {
                                inner_x = cx + cw - cell_pad - cell_w;
                            }
                        }
                        cn = lnv_ui_get_node_(self->ui, cell);
                        if (cn != NULL) {
                            lnv_uilay_arrange_node_ext_(self->ui, cn, lnv_rect(inner_x, cy, cell_w, ch),
                                                        lnv_vec2(0.0f, 0.0f));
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
}

static void lnv_wtb_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvColor8 bg, hdr_bg, border_c, border_strong_c, sel_c, hover_c, text_c, accent_c, focus_c, stripe_c;
    LnvCornerRadii rad;
    LnvPaint p_bg, p_hdr, p_border, p_border_strong, p_sel, p_hover, p_stripe, p_accent;
    LnvStroke outer_s;
    float row_h, hdr_h, body_y, body_h;
    LnvVec2 scroll;
    uint32_t first_row, last_row, r, c;
    bool is_rtl, focused;
    if (st == NULL || n == NULL) return;

    bg = lnv_w_theme_color_(self->ui, n, "color.surface", lnv_color8(0xFAu, 0xFBu, 0xFCu, 0xFFu));
    hdr_bg = lnv_w_theme_color_(self->ui, n, "color.surfaceSubtle", lnv_color8(0xECu, 0xEFu, 0xF4u, 0xFFu));
    border_c = lnv_w_theme_color_(self->ui, n, "color.border", lnv_color8(0xD8u, 0xDEu, 0xE8u, 0xFFu));
    border_strong_c = lnv_w_theme_color_(self->ui, n, "color.borderStrong", border_c);
    accent_c = lnv_w_theme_color_(self->ui, n, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
    focus_c = lnv_w_theme_color_(self->ui, n, "color.focusRing", accent_c);
    text_c = lnv_w_effective_fg_(self->ui, n);
    sel_c = lnv_w_theme_color_(self->ui, n, "color.list.selected",
                               lnv_color8(accent_c.r, accent_c.g, accent_c.b, 48u));
    hover_c = lnv_w_theme_color_(self->ui, n, "color.list.hover",
                                 lnv_color8(accent_c.r, accent_c.g, accent_c.b, 20u));
    stripe_c = lnv_w_color_with_alpha_(hdr_bg, 0.48f);
    rad = lnv_w_theme_radii_(self->ui, n, "radius.sm", 5.0f);
    is_rtl = (n->layout_cache.direction == 2u);
    focused = (n->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u;

    p_bg = lnv_paint_solid(bg);
    p_hdr = lnv_paint_solid(hdr_bg);
    p_border = lnv_paint_solid(lnv_w_color_with_alpha_(border_c, 0.65f));
    p_border_strong = lnv_paint_solid(border_strong_c);
    p_sel = lnv_paint_solid(sel_c);
    p_hover = lnv_paint_solid(hover_c);
    p_stripe = lnv_paint_solid(stripe_c);
    p_accent = lnv_paint_solid(accent_c);

    lnv_canvas_fill_rounded_rect(canvas, bounds, rad, &p_bg);

    row_h = fmaxf(8.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    hdr_h = lnv_wtb_show_header_(self->ui, n)
                ? fmaxf(12.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                : 0.0f;
    body_y = bounds.y + hdr_h;
    body_h = fmaxf(0.0f, bounds.h - hdr_h);
    scroll = lnv_wtb_scroll_offset_(self->ui, n);

    first_row = (uint32_t)floorf(scroll.y / row_h);
    last_row = (uint32_t)ceilf((scroll.y + body_h) / row_h) + 1u;
    if (first_row > st->row_count) first_row = st->row_count;
    if (last_row > st->row_count) last_row = st->row_count;

    /* Draw visible row backgrounds + subtle dark/light zebra + hover + selection + grid lines. */
    {
        bool focus_visible = (n->states & LNV_STATE_FOCUS_VISIBLE) != 0u;
        bool drew_row_focus = false;
        (void)focus_c;
        lnv_canvas_push_clip_rect(canvas, lnv_rect(bounds.x + 1.0f, body_y, fmaxf(0.0f, bounds.w - 2.0f), fmaxf(0.0f, body_h - 1.0f)));
        for (r = first_row; r < last_row; ++r) {
            float ry = body_y + (float)r * row_h - scroll.y;
            LnvRect rr = lnv_rect(bounds.x + 1.0f, ry, fmaxf(0.0f, bounds.w - 2.0f), row_h);
            uint64_t rk = lnv_wtb_row_key_(st->model, r);
            uint64_t dummy = 0ull;
            bool is_sel = lnv_hashmap_u64_get(&st->selected_keys, rk, &dummy);
            if (is_sel) {
                lnv_canvas_fill_rect(canvas, rr, &p_sel);
                if (r == st->primary_selected) {
                    float bar_x = is_rtl ? (rr.x + rr.w - 2.5f) : rr.x;
                    lnv_canvas_fill_rect(canvas, lnv_rect(bar_x, ry + 2.0f, 2.5f, fmaxf(0.0f, row_h - 4.0f)), &p_accent);
                    if (focused && focus_visible) {
                        lnv_w_draw_row_focus_ring_(self->ui, n, canvas,
                                                   lnv_rect(rr.x + 0.5f, ry + 0.5f, fmaxf(0.0f, rr.w - 1.0f),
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
            lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(bounds.x + 1.0f, ry + row_h - 1.0f,
                                                           fmaxf(0.0f, bounds.w - 2.0f), 1.0f,
                                                           lnv_ui_effective_content_scale_(self->ui, n->self_handle)),
                                 &p_border);
        }
        lnv_canvas_pop(canvas);

        /* Draw sticky header row last so it stays above scrolled data rows. */
        if (hdr_h > 0.0f) {
            float col_x = is_rtl ? (bounds.x + bounds.w + scroll.x) : (bounds.x - scroll.x);
            LnvRect hr = lnv_rect(bounds.x + 1.0f, bounds.y + 1.0f, fmaxf(0.0f, bounds.w - 2.0f), fmaxf(0.0f, hdr_h - 1.0f));
            lnv_canvas_push_clip_rect(canvas, hr);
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
                    lnv_canvas_fill_rect(canvas, lnv_rect(cx, bounds.y + 1.0f, cw, fmaxf(0.0f, hdr_h - 2.0f)), &sort_bg);
                } else if ((int32_t)c == st->hovered_col) {
                    lnv_canvas_fill_rect(canvas, lnv_rect(cx, bounds.y + 1.0f, cw, fmaxf(0.0f, hdr_h - 2.0f)), &p_hover);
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
                    (void)lnv_w_text_cache_measure_(self->ui, n, &st->columns[c].title_tc, &tp);
                    lnv_w_text_cache_draw_(
                        self->ui, canvas, &st->columns[c].title_tc,
                        lnv_vec2(tx, bounds.y + fmaxf(0.0f, (hdr_h - st->columns[c].title_tc.measured_h) * 0.5f)),
                        lnv_rect(cx + cell_pad, bounds.y, fmaxf(0.0f, cw - cell_pad * 2.0f), hdr_h), true,
                        is_sorted ? accent_c : text_c);
                }
                if (is_sorted) {
                    float ix = is_rtl ? (cx + cell_pad) : (cx + cw - cell_pad - 10.0f);
                    LnvRect ibox = lnv_rect(ix, bounds.y + (hdr_h - 10.0f) * 0.5f, 10.0f, 10.0f);
                    lnv_w_draw_icon_(canvas, (st->sort_dir == LNV_SORT_ASC) ? "chevron-up" : "chevron-down",
                                     ibox, accent_c);
                }
                {
                    float sep_x = is_rtl ? cx : (cx + cw - 1.0f);
                    lnv_canvas_fill_rect(canvas, lnv_w_snap_vrule_(sep_x, bounds.y + 5.0f, 1.0f,
                                                                   fmaxf(0.0f, hdr_h - 10.0f),
                                                                   lnv_ui_effective_content_scale_(self->ui, n->self_handle)),
                                         &p_border);
                }
                col_x = is_rtl ? (col_x - cw) : (col_x + cw);
            }
            lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(bounds.x + 1.0f, bounds.y + hdr_h - 1.0f,
                                                           fmaxf(0.0f, bounds.w - 2.0f), 1.0f,
                                                           lnv_ui_effective_content_scale_(self->ui, n->self_handle)),
                                 &p_border_strong);
            lnv_canvas_pop(canvas);
        }

        memset(&outer_s, 0, sizeof(outer_s));
        outer_s.width = 1.0f;
        outer_s.align = LNV_STROKE_INSIDE;
        {
            LnvPaint p_outer = lnv_paint_solid(border_c);
            lnv_canvas_stroke_rounded_rect(canvas, bounds, rad, &outer_s, &p_outer);
        }
        if (focus_visible && !drew_row_focus) {
            lnv_w_draw_focus_ring_(self->ui, n, canvas, bounds, rad);
            st->last_focus_ring_mode = 2u;
        } else {
            st->last_focus_ring_mode = drew_row_focus ? 1u : 0u;
        }
    }
}

uint8_t lnv_wtb_last_focus_ring_mode_for_test_(const LnvUi *ui, LnvNode node)
{
    LnvUiTableViewState_ *st = NULL;
    if (lnv_wtb_resolve_(ui, node, &st, NULL) != LNV_OK || st == NULL) return 0u;
    return st->last_focus_ring_mode;
}

static bool lnv_wtb_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiTableViewState_ *st = (LnvUiTableViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL || (n->states & LNV_STATE_DISABLED) != 0u || event == NULL) return false;

    if (event->type == LNV_UI_EVENT_POINTER_LEAVE) {
        if (st->hovered_row != -1 || st->hovered_col != -1) {
            st->hovered_row = -1;
            st->hovered_col = -1;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && !st->resizing) {
        float ptx = event->position.x;
        float pty = event->position.y;
        float hdr_h = lnv_wtb_show_header_(self->ui, n)
                          ? fmaxf(12.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                          : 0.0f;
        float row_h = fmaxf(8.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
        LnvVec2 scroll = lnv_wtb_scroll_offset_(self->ui, n);
        bool is_rtl = (n->layout_cache.direction == 2u);
        int32_t next_row = -1, next_col = -1;
        if (isfinite(ptx) && isfinite(pty) && ptx >= 0.0f && ptx < n->layout.bounds.w && pty >= 0.0f &&
            pty < n->layout.bounds.h) {
            if (hdr_h > 0.0f && pty < hdr_h) {
                float col_x = is_rtl ? (n->layout.bounds.w + scroll.x) : -scroll.x;
                uint32_t c;
                for (c = 0u; c < st->col_count; ++c) {
                    float cw, cx;
                    if (st->columns[c].desc.hidden) continue;
                    cw = st->columns[c].desc.width_dip;
                    cx = is_rtl ? (col_x - cw) : col_x;
                    if (ptx >= cx && ptx < cx + cw) {
                        next_col = (int32_t)c;
                        break;
                    }
                    col_x = is_rtl ? (col_x - cw) : (col_x + cw);
                }
            } else if (pty >= hdr_h && st->row_count > 0u) {
                double raw = floor(((double)(pty - hdr_h) + (double)scroll.y) / (double)row_h);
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
        float ptx = event->position.x;
        float pty = event->position.y;
        float hdr_h = lnv_wtb_show_header_(self->ui, n)
                          ? fmaxf(12.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_HEADER_HEIGHT, 30.0f))
                          : 0.0f;
        float row_h = fmaxf(8.0f, lnv_wtb_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
        LnvVec2 scroll = lnv_wtb_scroll_offset_(self->ui, n);
        bool is_rtl = (n->layout_cache.direction == 2u);

        if (hdr_h > 0.0f && pty >= 0.0f && pty < hdr_h) {
            float col_x = is_rtl ? (n->layout.bounds.w + scroll.x) : -scroll.x;
            uint32_t c;
            for (c = 0u; c < st->col_count; ++c) {
                float cw, cx, edge_x;
                if (st->columns[c].desc.hidden) continue;
                cw = st->columns[c].desc.width_dip;
                cx = is_rtl ? (col_x - cw) : col_x;
                edge_x = is_rtl ? cx : (cx + cw);
                if (st->columns[c].desc.resizable && fabsf(ptx - edge_x) <= LNV_WTB_RESIZE_HIT_HALF_DIP) {
                    st->resizing = true;
                    st->resize_col_idx = c;
                    st->resize_start_x = event->input->u.pointer.x;
                    st->resize_start_w = cw;
                    return true;
                }
                if (ptx >= cx && ptx < cx + cw) {
                    if (st->columns[c].desc.sortable) {
                        LnvSortDirection next_dir = LNV_SORT_ASC;
                        if (st->sort_col_id == st->columns[c].desc.column_id && st->sort_dir == LNV_SORT_ASC) {
                            next_dir = LNV_SORT_DESC;
                        }
                        (void)lnv_table_view_request_sort(self->ui, self->node, st->columns[c].desc.column_id,
                                                          next_dir, NULL);
                    }
                    return true;
                }
                col_x = is_rtl ? (col_x - cw) : (col_x + cw);
            }
        } else if (pty >= hdr_h && st->row_count > 0u) {
            uint32_t row = (uint32_t)floorf((pty - hdr_h + scroll.y) / row_h);
            if (row < st->row_count) {
                bool clear = (lnv_wtb_selection_mode_(self->ui, n) != 2u);
                (void)lnv_table_view_set_selected_row(self->ui, self->node, row, clear);
                return true;
            }
        }
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && event->input != NULL && st->resizing) {
        if (st->resize_col_idx < st->col_count) {
            LnvWtbColumn_ *col = &st->columns[st->resize_col_idx];
            float dx = event->input->u.pointer.x - st->resize_start_x;
            float nw = st->resize_start_w + ((n->layout_cache.direction == 2u) ? -dx : dx);
            float min_w = fmaxf(8.0f, col->desc.min_width_dip);
            if (nw < min_w) nw = min_w;
            if (col->desc.max_width_dip > 0.0f && nw > col->desc.max_width_dip) nw = col->desc.max_width_dip;
            col->desc.width_dip = nw;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            return true;
        }
    }

    if (event->type == LNV_UI_EVENT_POINTER_UP && st->resizing) {
        st->resizing = false;
        return true;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL && st->row_count > 0u) {
        LnvKey k = event->input->u.key.key;
        uint32_t cur = (st->primary_selected < st->row_count) ? st->primary_selected : 0u;
        if (k == LNV_KEY_DOWN && cur + 1u < st->row_count) {
            (void)lnv_table_view_set_selected_row(self->ui, self->node, cur + 1u, true);
            return true;
        }
        if (k == LNV_KEY_UP && cur > 0u) {
            (void)lnv_table_view_set_selected_row(self->ui, self->node, cur - 1u, true);
            return true;
        }
        if (k == LNV_KEY_HOME) {
            (void)lnv_table_view_set_selected_row(self->ui, self->node, 0u, true);
            return true;
        }
        if (k == LNV_KEY_END) {
            (void)lnv_table_view_set_selected_row(self->ui, self->node, st->row_count - 1u, true);
            return true;
        }
        if (k == LNV_KEY_RETURN) {
            (void)lnv_uiev_dispatch_ext_(self->ui, self->node, LNV_UI_EVENT_ITEM_ACTIVATE, LNV_ROUTING_BUBBLE, NULL);
            return true;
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

LnvResult lnv_table_view_set_columns(LnvUi *ui, LnvNode table_view,
                                     const LnvTableColumnDesc *columns, uint32_t count)
{
    LnvUiTableViewState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvWtbColumn_ *next = NULL;
    uint32_t i;
    LnvResult r;

    if (count > LNV_WTB_MAX_COLUMNS) return LNV_ERR_LIMIT_EXCEEDED;
    if (count > 0u && columns == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wtb_resolve_(ui, table_view, &st, &n);
    if (r != LNV_OK) return r;

    for (i = 0u; i < count; ++i) {
        if (columns[i].size != 0u && columns[i].size < (uint32_t)sizeof(LnvTableColumnDesc)) {
            return LNV_ERR_INVALID_ARGUMENT;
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
                if (len > LNV_WTB_MAX_TITLE_BYTES) len = LNV_WTB_MAX_TITLE_BYTES;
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
    lnv_wtb_free_columns_(ui, st);
    st->columns = next;
    st->col_count = count;
    st->col_cap = count;
    st->struct_version++;

    lnv_ui_mark_node_dirty_handle_(ui, table_view,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_table_view_set_model(LnvUi *ui, LnvNode table_view, LnvListModel *model)
{
    LnvUiTableViewState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wtb_resolve_(ui, table_view, &st, &n);
    if (r != LNV_OK) return r;

    if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->unsubscribe != NULL &&
        st->model_token != 0ull) {
        LnvListModel *old_m = st->model;
        uint64_t old_tok = st->model_token;
        st->model = NULL;
        st->model_token = 0ull;
        ui->callback_depth++;
        old_m->vtbl->unsubscribe(old_m, old_tok);
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
        r = lnv_wtb_resolve_(ui, table_view, &st, &n);
        if (r != LNV_OK) return r;
    }
    st->model = model;
    st->row_count = lnv_wtb_model_count_(model);
    st->struct_version++;
    lnv_hashmap_u64_clear(&st->selected_keys);
    st->primary_selected = LNV_LIST_NO_INDEX;

    if (model != NULL && model->vtbl != NULL && model->vtbl->subscribe != NULL) {
        uint64_t tok = 0ull;
        ui->callback_depth++;
        r = model->vtbl->subscribe(model, lnv_wtb_on_model_changed_, st, &tok);
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
        if (lnv_wtb_resolve_(ui, table_view, &st, &n) != LNV_OK) {
            if (r == LNV_OK && model->vtbl->unsubscribe != NULL && tok != 0ull) {
                model->vtbl->unsubscribe(model, tok);
            }
            return LNV_ERR_STALE_HANDLE;
        }
        if (r != LNV_OK) {
            st->model = NULL;
            st->row_count = 0u;
            return r;
        }
        st->model_token = tok;
    }

    lnv_ui_mark_node_dirty_handle_(ui, table_view,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_table_view_set_delegate(LnvUi *ui, LnvNode table_view,
                                      const LnvTableCellDelegate *delegate)
{
    LnvUiTableViewState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wtb_resolve_(ui, table_view, &st, &n);
    if (r != LNV_OK) return r;

    if (delegate != NULL && delegate->size != 0u && delegate->size < (uint32_t)sizeof(LnvTableCellDelegate)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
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

LnvResult lnv_table_view_request_sort(LnvUi *ui, LnvNode table_view,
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
    r = lnv_wtb_resolve_(ui, table_view, &st, &n);
    if (r != LNV_OK) return r;

    for (i = 0u; i < st->col_count; ++i) {
        if (st->columns[i].desc.column_id == column_id) {
            found = true;
            break;
        }
    }
    if (!found) return LNV_ERR_NOT_FOUND;

    st->sort_epoch++;
    st->sort_col_id = column_id;
    st->sort_dir = dir;
    st->sort_pending = (dir != LNV_SORT_NONE);
    if (out_sort_epoch != NULL) *out_sort_epoch = st->sort_epoch;

    args.column_id = column_id;
    args.direction = dir;
    args.sort_epoch = st->sort_epoch;
    (void)lnv_uiev_dispatch_ext_(ui, table_view, LNV_UI_EVENT_SORT_REQUEST, LNV_ROUTING_BUBBLE, &args);
    lnv_ui_mark_node_dirty_handle_(ui, table_view, LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_table_view_commit_sort(LnvUi *ui, LnvNode table_view,
                                     uint64_t sort_epoch, uint32_t column_id,
                                     LnvSortDirection dir, bool *out_committed)
{
    LnvUiTableViewState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r;
    if (dir > LNV_SORT_DESC) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wtb_resolve_(ui, table_view, &st, &n);
    if (r != LNV_OK) return r;

    if (sort_epoch == 0ull || sort_epoch != st->sort_epoch) {
        if (out_committed != NULL) *out_committed = false;
        return LNV_OK;
    }
    st->sort_col_id = column_id;
    st->sort_dir = dir;
    st->committed_epoch = sort_epoch;
    st->sort_pending = false;
    st->row_count = lnv_wtb_model_count_(st->model);
    st->struct_version++;
    lnv_wtb_remap_selection_on_reset_(st);
    if (out_committed != NULL) *out_committed = true;
    lnv_ui_mark_node_dirty_handle_(ui, table_view, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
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

LnvResult lnv_table_view_set_selected_row(LnvUi *ui, LnvNode table_view,
                                          uint32_t row_index, bool clear_others)
{
    LnvUiTableViewState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wtb_resolve_(ui, table_view, &st, &n);
    if (r != LNV_OK) return r;

    if (clear_others) {
        lnv_hashmap_u64_clear(&st->selected_keys);
        st->primary_selected = LNV_LIST_NO_INDEX;
    }
    if (row_index != LNV_LIST_NO_INDEX) {
        uint64_t key;
        if (row_index >= st->row_count) return LNV_ERR_INVALID_ARGUMENT;
        key = lnv_wtb_row_key_(st->model, row_index);
        r = lnv_hashmap_u64_set(&st->selected_keys, key, 2ull);
        if (r != LNV_OK) return r;
        st->primary_selected = row_index;
    }
    (void)lnv_uiev_dispatch_ext_(ui, table_view, LNV_UI_EVENT_SELECTION_CHANGE, LNV_ROUTING_BUBBLE, NULL);
    lnv_ui_mark_node_dirty_handle_(ui, table_view, LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_table_view_get_selected_rows(const LnvUi *ui, LnvNode table_view,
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
    uint32_t width, i;

    /* Per LnvJob contract, Lunivect does not touch the LnvJob record once fn starts. */
    lnv_free(alloc, ctx, sizeof(LnvTableSortJobCtx_), LNV_ALIGNOF(LnvTableSortJobCtx_));

    if (lnv_wtb_sort_cancelled_(cancel_epoch, expected_epoch)) {
        on_done(done_user, LNV_ERR_PRECONDITION, expected_epoch);
        return;
    }

    for (width = 1u; width < count; width *= 2u) {
        for (i = 0u; i < count; i += 2u * width) {
            uint32_t left = i;
            uint32_t mid = i + width;
            uint32_t right = i + 2u * width;
            uint32_t l, r, k;
            if (mid > count) mid = count;
            if (right > count) right = count;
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
        memcpy(indices, scratch, (size_t)count * sizeof(uint32_t));
        if (width > UINT32_MAX / 2u) break;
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

static const LnvWidgetCallbacks lnv_cb_table_view_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wtb_init_, lnv_wtb_fini_, lnv_wtb_measure_, lnv_wtb_arrange_, lnv_wtb_draw_,
    lnv_wtb_event_, lnv_wtb_semantics_, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL,
};

LnvResult lnv_ui_register_widget_table_view(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_table_view_, &lnv_cb_table_view_,
                                             sizeof(LnvUiTableViewState_),
                                             LNV_ALIGNOF(LnvUiTableViewState_));
}
