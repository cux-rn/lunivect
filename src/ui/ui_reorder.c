/*
 * Lunivect UI - the rows of ListView and TableView in a drag: which ones, where they go, and moving them without a pointer
 * (RFC-0040 §5, §8.2, §8.3).
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"

#include <math.h>
#include <string.h>

#define LNV_UIDRAG_MAX_KEYS_ 4096u /* rows that are found again after LNV_LIST_CHANGE_RESET, as in the selection of a list */
#define LNV_UIDRAG_TRIES_ 4u       /* when a model changes each time it is asked something */

const LnvUiRowsHooks_ *lnv_uidrag_rows_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiClassEntry_ *cls = n != NULL ? lnv_uireg_class_by_slot_(ui, n->class_slot) : NULL;
    if (cls != NULL && cls->id == LNV_WIDGET_LIST_VIEW) return &lnv_uidrag_rows_list_view_;
    if (cls != NULL && cls->id == LNV_WIDGET_TABLE_VIEW) return &lnv_uidrag_rows_table_view_;
    return NULL;
}

bool lnv_uidrag_is_behind_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    LnvUiRows_ rows;
    memset(&rows, 0, sizeof(rows));
    if (hooks != NULL) hooks->info(ui, n, &rows);
    return rows.ahead;
}

bool lnv_uidrag_is_told_(LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    LnvUiRows_ rows;
    uint32_t count;
    if (hooks == NULL) return true;
    memset(&rows, 0, sizeof(rows));
    hooks->info(ui, n, &rows);
    if (rows.model == NULL || rows.model->vtbl->count == NULL) return true;
    count = rows.model->vtbl->count(rows.model);
    return rows.count == (count < LNV_LIST_MAX_ITEMS ? count : LNV_LIST_MAX_ITEMS);
}

void lnv_uidrag_take_in_(LnvUi *ui, LnvUiDragPayload_ *p)
{
    LnvUi *from = p != NULL && p->ui != NULL && p->ui != ui && lnv_uidrag_is_quiet_(p->ui) ? p->ui : NULL;
    ui->callback_depth++; /* none of both UIs can be destroyed meanwhile */
    if (from != NULL) from->callback_depth++;
    lnv_w_list_view_catch_up_(ui);
    if (from != NULL) {
        lnv_w_list_view_catch_up_(from);
        from->callback_depth--;
        lnv_ui_flush_deferred_destroys_(from);
    }
    ui->callback_depth--; /* the callers have nodes in hand: what is destroyed goes when they are through */
}

static uint64_t lnv_uidrag_key_(const LnvUiRows_ *rows, uint32_t row)
{
    const LnvListModel *m = rows->model;
    return m != NULL && m->vtbl->item_key != NULL && row < rows->count && !rows->ahead ? m->vtbl->item_key(m, row) : 0u;
}

void lnv_uidrag_place_key_(LnvUi *ui, const LnvUiNode_ *n, LnvDropPlace *place)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    uint32_t tries;
    if (hooks == NULL) return;
    lnv_ui_begin_read_only_(ui);
    for (tries = 0u; tries < LNV_UIDRAG_TRIES_ && place->where != LNV_DROP_CONTROL && place->key == 0u; ++tries) {
        uint32_t changes = d->changes;
        LnvUiRows_ rows;
        uint64_t key;
        memset(&rows, 0, sizeof(rows));
        hooks->info(ui, n, &rows);
        key = lnv_uidrag_key_(&rows, place->index);
        if (d->changes != changes) continue;
        place->key = key;
        break;
    }
    lnv_ui_end_read_only_(ui);
}

/* ==== Ranges ================================================================================= */

LnvResult lnv_uidrag_make_ranges_(const LnvAllocator *alloc, const LnvListRange *ranges, uint32_t count, LnvUiDragRanges_ **out)
{
    size_t bytes = sizeof(LnvUiDragRanges_), list;
    LnvUiDragRanges_ *made;
    uint32_t i;
    if (lnv_mul_overflow_size(count, sizeof(LnvListRange), &list) || lnv_add_overflow_size(bytes, list, &bytes)) return LNV_ERR_OVERFLOW;
    made = (LnvUiDragRanges_ *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvUiDragRanges_));
    if (made == NULL) return LNV_ERR_OUT_OF_MEMORY;
    made->alloc = alloc;
    made->refs = 1u;
    made->range_count = count;
    made->count = 0u;
    if (count > 0u) memcpy(made + 1, ranges, list);
    for (i = 0u; i < count; ++i) made->count += ranges[i].count;
    *out = made;
    return LNV_OK;
}

static void lnv_uidrag_release_ranges_(LnvUiDragRanges_ *r)
{
    if (r == NULL || --r->refs > 0u) return;
    lnv_free(r->alloc, r, sizeof(*r) + (size_t)r->range_count * sizeof(LnvListRange), LNV_ALIGNOF(LnvUiDragRanges_));
}

void lnv_uidrag_set_ranges_(LnvUiDragPayload_ *p, LnvUiDragRanges_ *ranges)
{
    lnv_uidrag_release_ranges_(p->ranges);
    p->ranges = ranges;
    p->items.ranges = ranges != NULL && ranges->range_count > 0u ? (const LnvListRange *)(const void *)(ranges + 1) : NULL;
    p->items.range_count = ranges != NULL ? ranges->range_count : 0u;
    if (p->items.ids == NULL) p->items.count = ranges != NULL ? ranges->count : 0u;
}

LnvDragItems lnv_uidrag_lend_(LnvUiDragPayload_ *p)
{
    p->refs++;
    if (p->items.ranges != NULL) p->ranges->refs++;
    return p->items;
}

void lnv_uidrag_give_back_(LnvUiDragPayload_ *p, const LnvDragItems *lent)
{
    if (lent->ranges != NULL) {
        lnv_uidrag_release_ranges_((LnvUiDragRanges_ *)(void *)((char *)(uintptr_t)lent->ranges - sizeof(LnvUiDragRanges_)));
    }
    lnv_uidrag_payload_release_(p);
}

static bool lnv_uidrag_in_ranges_(const LnvDragItems *items, uint32_t row)
{
    uint32_t lo = 0u, hi = items->ranges != NULL ? items->range_count : 0u;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        const LnvListRange *r = &items->ranges[mid];
        if (row < r->first) hi = mid;
        else if (row - r->first < r->count) return true;
        else lo = mid + 1u;
    }
    return false;
}

bool lnv_uidrag_has_row_(const LnvUi *ui, const LnvUiDragPayload_ *p, const LnvUiNode_ *n, uint32_t row)
{
    return p != NULL && p->ui == ui && p->items.list.id == n->self_handle.id && lnv_uidrag_in_ranges_(&p->items, row);
}

/* ==== Which rows ============================================================================= */

bool lnv_uidrag_shares_(const LnvUi *ui, const LnvUiDragPayload_ *p, LnvVec2 pos, LnvNode child)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, p->source);
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    LnvDragItems there;
    LnvVec buf;
    uint32_t i, k;
    bool found = false;
    if (hooks != NULL) {
        uint32_t row;
        lnv_ui_begin_read_only_(ui->self_mut);
        row = lnv_uidrag_row_at_(ui, n, hooks, child, lnv_uiev_vp_to_local_(ui, n, lnv_uidrag_point_(ui, n, pos)));
        lnv_ui_end_read_only_(ui->self_mut);
        return lnv_uidrag_has_row_(ui, p, n, row);
    }
    /* A control of the application tells it by what a drag from there would take. */
    lnv_vec_init(&buf, ui->alloc, sizeof(LnvListRange), LNV_ALIGNOF(LnvListRange));
    (void)lnv_uidrag_find_items_(ui, p->source, child, pos, false, &buf, &there, NULL);
    if (there.ids != NULL && p->items.ids != NULL) {
        for (i = 0u; i < there.count && !found; ++i) {
            for (k = 0u; k < p->items.count && !found; ++k) found = there.ids[i] == p->items.ids[k];
        }
    } else {
        for (i = 0u, k = 0u; there.ranges != NULL && p->items.ranges != NULL && i < there.range_count &&
                             k < p->items.range_count && !found;) { /* both ascending */
            const LnvListRange *x = &there.ranges[i], *y = &p->items.ranges[k];
            found = x->first < y->first ? y->first - x->first < x->count : x->first - y->first < y->count;
            if (x->first < y->first) i++;
            else k++;
        }
    }
    lnv_vec_destroy(&buf);
    return found;
}

uint32_t lnv_uidrag_row_at_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, LnvNode hit, LnvVec2 at)
{
    LnvUiRows_ rows;
    uint32_t row = hit.id != n->self_handle.id ? hooks->of_node(ui, n, hit) : LNV_LIST_NO_INDEX;
    memset(&rows, 0, sizeof(rows));
    hooks->info(ui, n, &rows);
    if (row >= rows.count && lnv_rect_contains(rows.area, at)) {
        row = hooks->at(ui, n, at);
        if (row < rows.count && !lnv_rect_contains(hooks->rect(ui, n, row), at)) row = LNV_LIST_NO_INDEX;
    }
    return row < rows.count ? row : LNV_LIST_NO_INDEX;
}

/* The same for the node that is pressed: the row that it was then. */
static uint32_t lnv_uidrag_row_pressed_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, LnvNode hit, LnvVec2 at)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    if (hit.id == d->pressed_hit.id && d->pressed_list.id == n->self_handle.id) return d->pressed_row;
    return lnv_uidrag_row_at_(ui, n, hooks, hit, at);
}

void lnv_uidrag_hook_pressed_(LnvUi *ui, const LnvUiPointerTrack_ *tr)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, tr->pressed_node);
    const LnvUiRowsHooks_ *hooks;
    uint32_t tries;
    if (d->own != NULL) return; /* that has its own row */
    while ((hooks = lnv_uidrag_rows_(ui, n)) == NULL && n != NULL) n = lnv_ui_get_node_(ui, n->parent);
    d->pressed_hit = tr->pressed_node;
    d->pressed_list.id = 0u;
    if (hooks == NULL) return;
    d->pressed_list = n->self_handle;
    lnv_ui_begin_read_only_(ui);
    d->pressed_row = lnv_uidrag_row_at_(ui, n, hooks, tr->pressed_node, lnv_uiev_vp_to_local_(ui, n, lnv_uidrag_point_(ui, n, tr->down_pos)));
    for (tries = 0u; tries < LNV_UIDRAG_TRIES_; ++tries) {
        uint32_t changes = d->changes;
        LnvUiRows_ rows;
        memset(&rows, 0, sizeof(rows));
        hooks->info(ui, n, &rows);
        d->pressed_key = lnv_uidrag_key_(&rows, d->pressed_row);
        if (d->changes == changes) break;
        d->pressed_key = 0u;
    }
    lnv_ui_end_read_only_(ui);
}

static LnvResult lnv_uidrag_push_row_(LnvVec *buf, uint32_t row)
{
    LnvUiListRange_ one;
    one.start = one.end = row;
    return lnv_vec_push(buf, &one);
}

/* LnvUiListRange_ in `buf` become LnvListRange, in order. The number of rows. */
static uint32_t lnv_uidrag_sort_out_(LnvVec *buf)
{
    uint32_t count = 0u;
    size_t i;
    lnv_w_list_ranges_sort_(buf);
    for (i = 0u; i < buf->count; ++i) {
        LnvUiListRange_ from = *LNV_VEC_AT(buf, LnvUiListRange_, i);
        LnvListRange to;
        to.first = from.start;
        to.count = from.end - from.start + 1u;
        memcpy(lnv_vec_at(buf, i), &to, sizeof(to));
        count += to.count;
    }
    return count;
}

typedef char lnv_uidrag_ranges_fit_[sizeof(LnvUiListRange_) == sizeof(LnvListRange) ? 1 : -1];

LnvResult lnv_uidrag_find_items_(const LnvUi *ui, LnvNode node, LnvNode hit, LnvVec2 pos, bool up, LnvVec *buf,
                                 LnvDragItems *out, uint32_t *out_row)
{
    uint32_t guard = 0u;
    LnvResult r = LNV_OK;
    memset(out, 0, sizeof(*out));
    if (out_row != NULL) *out_row = LNV_LIST_NO_INDEX;
    while (node.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
        const LnvUiClassEntry_ *cls = n != NULL ? lnv_uireg_class_by_slot_(ui, n->class_slot) : NULL;
        const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
        LnvVec2 at;
        if (cls == NULL) break;
        at = lnv_uiev_vp_to_local_(ui, n, lnv_uidrag_point_(ui, n, pos));
        if (hooks != NULL) {
            const LnvUiDrag_ *d = lnv_uidrag_get_(ui);
            uint32_t row = LNV_LIST_NO_INDEX, tries, changes;
            if (lnv_uidrag_is_behind_(ui, node)) break;
            lnv_ui_begin_read_only_(ui->self_mut);
            for (tries = 0u; tries < LNV_UIDRAG_TRIES_; ++tries) {
                changes = d->changes;
                row = lnv_uidrag_row_pressed_(ui, n, hooks, hit, at);
                if (row == LNV_LIST_NO_INDEX) break;
                r = hooks->is_selected(ui, n, row) ? hooks->selected(ui, n, buf) : LNV_OK;
                /* The model may have answered with something else than before. */
                if (r == LNV_OK && buf->count == 0u) r = lnv_uidrag_push_row_(buf, row);
                if (r != LNV_OK || d->changes == changes) break;
                buf->count = 0u; /* these rows have other numbers now */
            }
            if (tries == LNV_UIDRAG_TRIES_) { /* nobody knows what is selected, but the one that was pressed is known */
                row = lnv_uidrag_row_pressed_(ui, n, hooks, hit, at);
                if (row != LNV_LIST_NO_INDEX) r = lnv_uidrag_push_row_(buf, row);
            }
            lnv_ui_end_read_only_(ui->self_mut);
            if (r == LNV_OK && buf->count > 0u) {
                out->ui = ui->self_mut;
                out->list = node;
                out->count = lnv_uidrag_sort_out_(buf);
                out->range_count = (uint32_t)buf->count;
                out->ranges = LNV_VEC_AT(buf, LnvListRange, 0u);
                if (out_row != NULL) *out_row = row;
            }
            break;
        }
        if (cls->resolved_cb.drag_items != NULL) {
            LnvWidgetSelf self;
            bool found;
            self.ui = ui->self_mut;
            self.node = node;
            self.state = n->widget_state;
            lnv_ui_begin_read_only_(ui->self_mut);
            found = cls->resolved_cb.drag_items(&self, at, out);
            lnv_ui_end_read_only_(ui->self_mut);
            if (!found || out->count == 0u) {
                memset(out, 0, sizeof(*out));
            } else {
                out->ui = ui->self_mut;
                out->list = node;
            }
            break;
        }
        if (!up) break;
        node = n->parent;
    }
    return r;
}

LnvNode lnv_uidrag_reorder_list_(LnvUi *ui, LnvNode hit, LnvVec2 pos)
{
    LnvNode node = hit;
    uint32_t guard = 0u;
    while (node.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
        const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
        if (n == NULL) break;
        if (hooks != NULL && lnv_uiev_can_reorder_(ui, n)) {
            LnvVec2 at = lnv_uiev_vp_to_local_(ui, n, lnv_uidrag_point_(ui, n, pos));
            if (lnv_uidrag_row_pressed_(ui, n, hooks, hit, at) != LNV_LIST_NO_INDEX) return node;
        }
        node = n->parent;
    }
    node.id = 0u;
    return node;
}

/* ==== Where they go ========================================================================== */

bool lnv_uidrag_is_reorder_(const LnvUi *ui, const LnvUiDragPayload_ *p, const LnvUiNode_ *n)
{
    return p != NULL && p->ui == ui && p->follows && p->items.count > 0u && p->items.list.id == n->self_handle.id &&
           lnv_uiev_can_reorder_(ui->self_mut, n);
}

bool lnv_uidrag_stays_(const LnvUiDragPayload_ *p, const LnvDropPlace *place)
{
    const LnvListRange *r = p->items.ranges;
    return place->where == LNV_DROP_BEFORE && p->items.range_count == 1u && place->index >= r->first &&
           place->index - r->first <= r->count;
}

static uint32_t lnv_uidrag_places_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *prop = lnv_uireg_prop_by_id_(ui, LNV_PROP_DROP_PLACES);
    LnvValue v;
    if (prop == NULL || !lnv_uiprop_is_applicable_(ui, n, prop)) return LNV_PROP_DROP_PLACES_BEFORE;
    (void)lnv_uiprop_eval_(ui, n, prop, &v);
    return v.type == LNV_VALUE_ENUM ? v.u.bits : LNV_PROP_DROP_PLACES_BEFORE;
}

static bool lnv_uidrag_rows_place_now_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks,
                                       const LnvUiDragPayload_ *p, LnvVec2 at, LnvDropPlace *out, LnvRect *out_mark)
{
    uint32_t places = lnv_uidrag_places_(ui, n), row;
    LnvUiRows_ rows;
    bool sideways, mirrored, after;
    LnvRect r, a;
    float t;
    memset(&rows, 0, sizeof(rows));
    hooks->info(ui, n, &rows);
    if (rows.count == 0u) return true;
    a = rows.area;
    at = lnv_vec2(fmaxf(a.x, fminf(at.x, a.x + a.w)), fmaxf(a.y, fminf(at.y, a.y + a.h)));
    row = hooks->at(ui, n, at);
    sideways = rows.grid != rows.horizontal;
    mirrored = rows.grid && !rows.horizontal && n->layout_cache.direction == 2u;
    if (row >= rows.count) {
        if (places == LNV_PROP_DROP_PLACES_ON) return true;
        row = rows.count - 1u;
        t = 1.0f;
        r = hooks->rect(ui, n, row);
    } else {
        r = hooks->rect(ui, n, row);
        t = sideways ? (at.x - r.x) / fmaxf(r.w, 1.0f) : (at.y - r.y) / fmaxf(r.h, 1.0f);
        if (mirrored) t = 1.0f - t;
        if (places == LNV_PROP_DROP_PLACES_ON || (places == LNV_PROP_DROP_PLACES_BOTH && t >= 0.25f && t < 0.75f)) {
            if (!lnv_uidrag_has_row_(ui, p, n, row)) {
                out->where = LNV_DROP_ON;
                out->index = row;
                out->key = lnv_uidrag_key_(&rows, row);
                *out_mark = lnv_rect_intersect(r, a);
                return true;
            }
            if (places == LNV_PROP_DROP_PLACES_ON) return false; /* into itself */
        }
    }
    after = t >= 0.5f;
    out->where = LNV_DROP_BEFORE;
    out->index = row + (after ? 1u : 0u);
    out->key = lnv_uidrag_key_(&rows, out->index);
    if (sideways) {
        float x = after != mirrored ? r.x + r.w + rows.gap * 0.5f : r.x - rows.gap * 0.5f;
        *out_mark = lnv_rect(fmaxf(a.x, fminf(x, a.x + a.w)), r.y, 0.0f, r.h);
    } else {
        float y = after ? r.y + r.h + rows.gap * 0.5f : r.y - rows.gap * 0.5f;
        *out_mark = lnv_rect(r.x, fmaxf(a.y, fminf(y, a.y + a.h)), r.w, 0.0f);
    }
    return true;
}

bool lnv_uidrag_rows_place_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, const LnvUiDragPayload_ *p,
                            LnvVec2 at, LnvDropPlace *out, LnvRect *out_mark)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    const LnvDropPlace nowhere = *out;
    const LnvRect all = *out_mark;
    uint32_t tries;
    for (tries = 0u; tries < LNV_UIDRAG_TRIES_; ++tries) {
        uint32_t changes = d->changes;
        bool fits = lnv_uidrag_rows_place_now_(ui, n, hooks, p, at, out, out_mark);
        if (d->changes == changes) return fits;
        *out = nowhere;
        *out_mark = all;
    }
    return false;
}

/* ==== The model changes meanwhile ============================================================ */

/* Reads the keys of the rows that are dragged. false: the model has changed meanwhile. */
static bool lnv_uidrag_read_keys_(const LnvUi *ui, LnvUiDrag_ *d, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, LnvVec *out)
{
    const LnvUiDragPayload_ *p = d->own;
    LnvUiRows_ rows;
    uint32_t changes = d->changes, i, k;
    uint64_t pressed;
    memset(&rows, 0, sizeof(rows));
    hooks->info(ui, n, &rows);
    out->count = 0u;
    pressed = lnv_uidrag_key_(&rows, d->pressed_row);
    for (i = 0u; d->changes == changes && i < p->items.range_count; ++i) {
        for (k = 0u; d->changes == changes && k < p->items.ranges[i].count; ++k) {
            uint64_t key = lnv_uidrag_key_(&rows, p->items.ranges[i].first + k);
            (void)lnv_vec_push(out, &key);
        }
    }
    if (d->changes != changes) return false;
    d->pressed_key = pressed;
    return true;
}

/* The drag of rows has begun; `row` is the one that was pressed. */
void lnv_uidrag_begin_rows_(LnvUi *ui, LnvUiDrag_ *d, uint32_t row)
{
    LnvUiDragPayload_ *p = d->own;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, p->items.list);
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    LnvUiRows_ rows;
    LnvVec keys;
    uint32_t tries;
    d->pressed_list = p->items.list;
    d->pressed_row = row;
    d->pressed_key = 0u;
    d->rows_lost = false;
    if (hooks == NULL || p->items.count == 0u) return;
    p->follows = true;
    memset(&rows, 0, sizeof(rows));
    hooks->info(ui, n, &rows);
    if (rows.model == NULL || rows.model->vtbl->item_key == NULL || rows.model->vtbl->index_of_key == NULL ||
        p->items.count > LNV_UIDRAG_MAX_KEYS_) {
        return;
    }
    /* A RESET that comes meanwhile must not find some of them: they are known when all are read. */
    lnv_vec_init(&keys, ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    if (lnv_vec_reserve(&keys, p->items.count) == LNV_OK) {
        lnv_ui_begin_read_only_(ui);
        for (tries = 0u; tries < LNV_UIDRAG_TRIES_; ++tries) {
            if (!lnv_uidrag_read_keys_(ui, d, n, hooks, &keys)) continue;
            lnv_vec_destroy(&p->keys);
            p->keys = keys;
            lnv_vec_init(&keys, ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
            break;
        }
        lnv_ui_end_read_only_(ui);
    }
    lnv_vec_destroy(&keys);
}

/* A place in the list moves with the row that it belongs to; one that is gone is no place any more. */
static void lnv_uidrag_follow_place_(LnvUiDropAsk_ *e, const LnvListChange *c)
{
    LnvDropPlace *at = &e->place;
    if (at->where == LNV_DROP_CONTROL || at->index == LNV_LIST_NO_INDEX) return; /* not known, and it stays so */
    if (c != NULL && c->kind == LNV_LIST_CHANGE_INSERT) {
        if (at->index >= c->index) at->index += c->count;
    } else if (c != NULL && c->kind == LNV_LIST_CHANGE_MOVE) {
        at->index = lnv_wlv_map_move_index_(at->index, c->index, c->count, c->to_index);
    } else if (c != NULL && c->kind == LNV_LIST_CHANGE_REMOVE && (at->index < c->index || at->where == LNV_DROP_BEFORE ||
                                                                 at->index - c->index >= c->count)) {
        if (at->index >= c->index) {
            bool gone = at->index - c->index < c->count;
            at->index = gone ? c->index : at->index - c->count;
            if (gone) at->key = 0u; /* it is in front of another row now */
        }
    } else {
        at->index = LNV_LIST_NO_INDEX;
        at->key = 0u;
        e->action = LNV_DRAG_ACTION_NONE;
    }
}

/* What is left of the rows, in `v` (LnvUiListRange_). The list draws them again: its model has changed. */
static void lnv_uidrag_put_rows_(LnvUi *ui, LnvUiDrag_ *d, LnvVec *v)
{
    LnvUiDragPayload_ *p = d->own;
    LnvUiDragRanges_ *ranges = NULL;
    if (v->count > 0u) {
        (void)lnv_uidrag_sort_out_(v);
        if (lnv_uidrag_make_ranges_(ui->alloc, LNV_VEC_AT(v, LnvListRange, 0u), (uint32_t)v->count, &ranges) != LNV_OK) ranges = NULL;
    }
    lnv_uidrag_set_ranges_(p, ranges);
    if (ranges == NULL) d->rows_lost = true;
}

/* Where the model has the row `key` now, or LNV_LIST_NO_INDEX. false: it has changed when it was asked, and nobody knows which numbers
 * the answer is about. */
static bool lnv_uidrag_find_key_(const LnvUi *ui, const LnvUiDrag_ *d, LnvNode list, uint64_t key, uint32_t *out_row)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, list);
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    uint32_t changes = d->changes, row;
    LnvUiRows_ rows;
    *out_row = LNV_LIST_NO_INDEX;
    memset(&rows, 0, sizeof(rows));
    if (hooks != NULL) hooks->info(ui, n, &rows);
    if (rows.model == NULL || rows.model->vtbl->index_of_key == NULL) return true;
    row = rows.model->vtbl->index_of_key(rows.model, key);
    if (d->changes != changes) return false;
    if (row < rows.count) *out_row = row;
    return true;
}

/* After LNV_LIST_CHANGE_RESET. The model is asked, and can do anything meanwhile. */
static void lnv_uidrag_find_again_(LnvUi *ui, LnvUiDrag_ *d)
{
    LnvUiDragPayload_ *p = d->own;
    LnvNode list = p->items.list;
    uint32_t serial = d->serial, pressed = LNV_LIST_NO_INDEX, tries;
    bool all = false;
    LnvVec found;
    size_t i;
    p->refs++;
    lnv_vec_init(&found, ui->alloc, sizeof(LnvUiListRange_), LNV_ALIGNOF(LnvUiListRange_));
    for (tries = 0u; tries < LNV_UIDRAG_TRIES_ && !all; ++tries) {
        found.count = 0u; /* if there have been others before, these have other numbers now */
        pressed = LNV_LIST_NO_INDEX;
        all = true;
        for (i = 0u; all && d->serial == serial && i < p->keys.count; ++i) {
            uint64_t key = *LNV_VEC_AT(&p->keys, uint64_t, i);
            uint32_t row;
            all = lnv_uidrag_find_key_(ui, d, list, key, &row);
            if (!all || row == LNV_LIST_NO_INDEX) continue;
            if (key == d->pressed_key) pressed = row;
            all = lnv_uidrag_push_row_(&found, row) == LNV_OK;
        }
    }
    if (d->serial == serial) {
        if (!all) found.count = 0u;
        d->rows_lost = false; /* it may have been said about another try */
        lnv_uidrag_put_rows_(ui, d, &found);
        d->pressed_row = all ? pressed : LNV_LIST_NO_INDEX;
    }
    lnv_vec_destroy(&found);
    lnv_uidrag_payload_release_(p);
}

/* The row that was pressed has another number, or has gone. */
static void lnv_uidrag_follow_pressed_(LnvUi *ui, LnvUiDrag_ *d, LnvNode list, const LnvListChange *c)
{
    if (d->pressed_list.id != list.id || d->pressed_row == LNV_LIST_NO_INDEX) return;
    if (c != NULL && c->kind == LNV_LIST_CHANGE_INSERT) {
        if (d->pressed_row >= c->index) d->pressed_row += c->count;
    } else if (c != NULL && c->kind == LNV_LIST_CHANGE_MOVE) {
        d->pressed_row = lnv_wlv_map_move_index_(d->pressed_row, c->index, c->count, c->to_index);
    } else if (c != NULL && c->kind == LNV_LIST_CHANGE_REMOVE) {
        if (d->pressed_row >= c->index) d->pressed_row = d->pressed_row - c->index < c->count ? LNV_LIST_NO_INDEX : d->pressed_row - c->count;
    } else {
        d->pressed_row = LNV_LIST_NO_INDEX;
        if (c != NULL && d->own == NULL && d->pressed_key != 0u && lnv_uidrag_pressed_(ui, list) != NULL) { /* else see lnv_uidrag_find_again_ */
            uint32_t tries, row = LNV_LIST_NO_INDEX;
            for (tries = 0u; tries < LNV_UIDRAG_TRIES_ && !lnv_uidrag_find_key_(ui, d, list, d->pressed_key, &row); ++tries) {}
            d->pressed_row = row;
        }
    }
    if (d->pressed_row == LNV_LIST_NO_INDEX) d->parts_made = false;
}

void lnv_uidrag_hook_changed_(LnvUi *ui, LnvNode list, const LnvListChange *c)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    LnvUiDragPayload_ *p = d->own;
    uint32_t kind = c != NULL ? c->kind : LNV_LIST_CHANGE_RESET;
    LnvVec v, tmp;
    LnvResult r = LNV_OK;
    size_t i;
    if (kind != LNV_LIST_CHANGE_UPDATE) {
        d->changes++;
        for (i = 0u; i < d->asks.count; ++i) {
            LnvUiDropAsk_ *e = LNV_VEC_AT(&d->asks, LnvUiDropAsk_, i);
            if (e->node.id == list.id) lnv_uidrag_follow_place_(e, c);
        }
        if (d->landing != NULL && d->landing->node.id == list.id) lnv_uidrag_follow_place_(d->landing, c);
        lnv_uidrag_follow_pressed_(ui, d, list, c);
    }
    if (p == NULL || p->items.list.id != list.id || (d->rows_lost && kind != LNV_LIST_CHANGE_RESET)) return; /* after that they can be there */
    if (kind == LNV_LIST_CHANGE_UPDATE) {
        if (d->pressed_row >= c->index && d->pressed_row - c->index < c->count) d->parts_made = false;
        return;
    }
    if (c == NULL) {
        p->keys.count = 0u;
        lnv_uidrag_set_ranges_(p, NULL);
        d->rows_lost = true;
        return;
    }
    if (kind == LNV_LIST_CHANGE_RESET) {
        lnv_uidrag_find_again_(ui, d);
        return;
    }
    lnv_vec_init(&v, ui->alloc, sizeof(LnvUiListRange_), LNV_ALIGNOF(LnvUiListRange_));
    lnv_vec_init(&tmp, ui->alloc, sizeof(LnvUiListRange_), LNV_ALIGNOF(LnvUiListRange_));
    for (i = 0u; r == LNV_OK && i < p->items.range_count; ++i) {
        LnvUiListRange_ one;
        one.start = p->items.ranges[i].first;
        one.end = one.start + p->items.ranges[i].count - 1u;
        r = lnv_vec_push(&v, &one);
    }
    if (r != LNV_OK) v.count = 0u;
    (void)lnv_w_list_ranges_change_(&v, &tmp, c);
    lnv_uidrag_put_rows_(ui, d, &v);
    lnv_vec_destroy(&v);
    lnv_vec_destroy(&tmp);
}

bool lnv_uidrag_hook_has_row_(const LnvUi *ui, uint32_t row)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    return d->own != NULL && lnv_uidrag_in_ranges_(&d->own->items, row);
}

/* ==== The picture ============================================================================ */

void lnv_uidrag_unmake_parts_(LnvUi *ui, LnvUiDrag_ *d)
{
    LnvVec parts = d->parts;
    LnvNode list = d->parts_of;
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, lnv_ui_get_node_(ui, list));
    size_t i;
    if (parts.count == 0u) return;
    lnv_vec_init(&d->parts, ui->alloc, sizeof(LnvUiRowPart_), LNV_ALIGNOF(LnvUiRowPart_));
    ui->callback_depth++;
    for (i = 0u; i < parts.count; ++i) {
        const LnvUiRowPart_ *part = LNV_VEC_AT(&parts, LnvUiRowPart_, i);
        if (lnv_ui_get_node_(ui, part->node) == NULL) continue;
        if (hooks != NULL) hooks->unmake(ui, list, part);
        else (void)lnv_node_destroy(ui, part->node);
    }
    ui->callback_depth--;
    lnv_vec_destroy(&parts);
}

void lnv_uidrag_hook_unmake_(LnvUi *ui, LnvNode list)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    if (d->parts_of.id != list.id) return;
    d->parts_made = false;
    lnv_uidrag_unmake_parts_(ui, d);
}

void lnv_uidrag_make_parts_(LnvUi *ui, LnvUiDrag_ *d)
{
    LnvNode list = d->own->items.list;
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, lnv_ui_get_node_(ui, list));
    uint32_t serial = d->serial, changes, row;
    if (hooks == NULL) return;
    lnv_uidrag_unmake_parts_(ui, d);
    /* A list that is behind would be asked for a row that the model may not have any more: with the next update. */
    if (d->serial != serial || d->own->items.range_count == 0u || lnv_uidrag_is_behind_(ui, list)) return;
    d->parts_made = true; /* also if it fails: there is a number to be seen then */
    row = d->pressed_row != LNV_LIST_NO_INDEX ? d->pressed_row : d->own->items.ranges[0].first;
    changes = d->changes;
    d->parts_of = list; /* from the first one on: if another delegate comes meanwhile, this one gets back what it has made */
    d->parts_size = lnv_vec2(0.0f, 0.0f);
    ui->callback_depth++;
    (void)hooks->make(ui, list, row, LNV_UIDRAG_PREVIEW_MAX_, &d->parts, &d->parts_size);
    ui->callback_depth--;
    if (d->changes != changes || lnv_uidrag_is_behind_(ui, list)) d->parts_made = false; /* `row` is another one now: once more */
    if (d->serial != serial) lnv_uidrag_unmake_parts_(ui, d); /* the drag is over, and what has been made since goes back */
}

/* ==== Telling users of a screen reader ======================================================= */

void lnv_uidrag_say_(LnvUi *ui, LnvNode node, uint32_t text, uint32_t a, uint32_t b)
{
    const char *from = lnv_ui_get_builtin_str_(ui, text);
    LnvStrBuf out;
    LnvResult r = LNV_OK;
    if (lnv_uidrag_get_(ui)->closing || lnv_ui_get_node_(ui, node) == NULL) return;
    lnv_strbuf_init(&out, ui->alloc);
    while (r == LNV_OK && *from != '\0') {
        if (from[0] == '{' && (from[1] == '0' || from[1] == '1') && from[2] == '}') {
            r = lnv_strbuf_appendf(&out, "%u", (unsigned)(from[1] == '0' ? a : b));
            from += 3;
        } else {
            r = lnv_strbuf_append_char(&out, *from++);
        }
    }
    if (r == LNV_OK && out.len <= LNV_UI_MAX_ANNOUNCE_BYTES) {
        (void)lnv_ui_semantic_announce(ui, lnv_semantic_id_node(node), LNV_LIVE_POLITE, lnv_strbuf_cstr(&out));
    }
    lnv_strbuf_destroy(&out);
}

uint32_t lnv_uidrag_new_row_(const LnvDragItems *items, uint32_t to)
{
    uint32_t before = 0u, i;
    for (i = 0u; i < items->range_count && items->ranges[i].first < to; ++i) {
        uint32_t left = to - items->ranges[i].first;
        before += left < items->ranges[i].count ? left : items->ranges[i].count;
    }
    return to - before;
}

void lnv_uidrag_moved_rows_(LnvUi *ui, LnvNode list, const LnvUiDragPayload_ *p, uint32_t row, bool last)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, list);
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    const LnvDragItems *items = &p->items;
    uint32_t first = row;
    LnvUiRows_ rows;
    if (hooks == NULL) return;
    memset(&rows, 0, sizeof(rows));
    hooks->info(ui, n, &rows);
    if (items->range_count > 0u && !rows.ahead) first = items->ranges[0].first; /* the application may know a better place */
    lnv_uidrag_say_(ui, list, LNV_UI_STR_DRAG_MOVED, first + 1u, rows.count);
    /* A list keeps what is in view where it is, so rows that come in front of its first one would be above it. But if the application
     * moves them later, there is nothing to be shown yet. */
    if (rows.ahead || (first != row && !p->by_key)) return;
    if (last && items->range_count > 0u) first = items->ranges[items->range_count - 1u].first + items->ranges[items->range_count - 1u].count - 1u;
    hooks->show(ui, list, first);
}

/* ==== Moving them without a pointer ========================================================== */

/* The place `steps` further for the rows of `items`. false: they stay. */
static bool lnv_uidrag_step_to_(const LnvUiRows_ *rows, const LnvDragItems *items, int32_t steps, bool lines, uint32_t *out)
{
    const LnvListRange *first = &items->ranges[0], *last = &items->ranges[items->range_count - 1u];
    uint32_t end = last->first + last->count;
    int64_t by = steps, to;
    if (steps == 0) return false;
    if (items->range_count > 1u) { /* first they come together */
        *out = steps < 0 ? first->first : end;
        return true;
    }
    if (lines && rows->across > 1u) {
        uint32_t line = first->first / rows->across;
        if (steps < 0 ? line == 0u : line == (rows->count - 1u) / rows->across) return false;
        by *= (int64_t)rows->across;
    }
    to = (steps < 0 ? (int64_t)first->first : (int64_t)end) + by;
    if (to < 0) to = 0;
    if (to > (int64_t)rows->count) to = (int64_t)rows->count;
    *out = (uint32_t)to;
    return *out < first->first || *out > end;
}

/* onDragOver and onDrop for `d->own` at the place `to` of `list`, as if it had been dropped there. If that is refused, or cannot
 * be, `d->own` is still over the list. */
static LnvResult lnv_uidrag_drop_rows_(LnvUi *ui, LnvUiDrag_ *d, LnvNode list, uint32_t to, LnvUiDropped_ *out_done)
{
    LnvResult r;
    uint32_t over;
    LnvUiDropAsk_ e, *asked;
    memset(&e, 0, sizeof(e));
    e.node = list;
    e.place.where = LNV_DROP_BEFORE;
    e.place.index = to;
    e.allowed = e.proposed = e.action = LNV_DRAG_ACTION_MOVE;
    e.offered = e.type = LNV_UIDRAG_NO_TYPE_;
    lnv_uidrag_enter_(ui, d, d->own, lnv_ui_node_viewport_(ui, list), LNV_DRAG_ACTION_MOVE);
    over = d->over_serial;
    r = lnv_vec_push(&d->asks, &e);
    if (r != LNV_OK) return r;
    asked = LNV_VEC_AT(&d->asks, LnvUiDropAsk_, 0u);
    lnv_uidrag_place_key_(ui, lnv_ui_get_node_(ui, list), &asked->place);
    if (asked->action == LNV_DRAG_ACTION_NONE) { /* the model has begun anew: nobody knows this place any more */
        d->asks.count = 0u;
        return LNV_OK;
    }
    lnv_uidrag_ask_(ui, d, 0u, LNV_DRAG_OVER_ENTERED);
    if (d->over_serial != over || lnv_uidrag_is_gone_(ui, d) || d->asks.count == 0u ||
        LNV_VEC_AT(&d->asks, LnvUiDropAsk_, 0u)->action == LNV_DRAG_ACTION_NONE) {
        return LNV_OK;
    }
    d->target = list;
    *out_done = lnv_uidrag_deliver_(ui, d, NULL);
    return LNV_OK;
}

/* The rows that a command moves, in `buf` (LnvListRange): `row`, or with it all that are selected. */
static LnvResult lnv_uidrag_command_rows_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row, LnvVec *buf, LnvDragItems *out)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    LnvUiRows_ rows;
    LnvResult r = LNV_OK;
    uint32_t tries;
    memset(out, 0, sizeof(*out));
    memset(&rows, 0, sizeof(rows));
    for (tries = 0u; tries < LNV_UIDRAG_TRIES_; ++tries) {
        uint32_t changes = d->changes, one = row;
        hooks->info(ui, n, &rows);
        if (one == LNV_LIST_NO_INDEX && rows.mode == 0u) one = rows.focused;
        if (one < rows.count && !hooks->is_selected(ui, n, one)) r = lnv_uidrag_push_row_(buf, one);
        else if (one < rows.count || row == LNV_LIST_NO_INDEX) r = hooks->selected(ui, n, buf);
        if (r != LNV_OK || d->changes == changes) break;
        buf->count = 0u;
    }
    if (r != LNV_OK || buf->count == 0u) return r;
    out->ui = ui->self_mut;
    out->list = n->self_handle;
    out->count = lnv_uidrag_sort_out_(buf);
    out->range_count = (uint32_t)buf->count;
    out->ranges = LNV_VEC_AT(buf, LnvListRange, 0u);
    return LNV_OK;
}

/* Whether a command can move rows of `list` now. Also a drag that is just leaving, or about to be dropped, has entries in `asks`. */
static LnvResult lnv_uidrag_can_move_(LnvUi *ui, const LnvUiDrag_ *d, LnvNode list)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, list);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (lnv_uidrag_rows_(ui, n) == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (d->closing || !lnv_uiev_can_reorder_(ui, n)) return LNV_ERR_PRECONDITION;
    return d->own != NULL || d->over || d->asks.count > 0u || d->landing != NULL ? LNV_ERR_BUSY : LNV_OK;
}

LnvResult lnv_uidrag_hook_move_(LnvUi *ui, LnvNode list, uint32_t row, int32_t steps, bool lines)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    const LnvUiNode_ *n;
    const LnvUiRowsHooks_ *hooks;
    LnvUiDragDesc desc = lnv_ui_drag_desc_default();
    LnvUiDragPayload_ *p = NULL;
    LnvUiRows_ rows;
    LnvDragItems items;
    LnvVec buf;
    LnvResult r;
    uint32_t to = 0u, serial, changes = d->changes;
    bool told;
    r = lnv_uidrag_can_move_(ui, d, list);
    if (r != LNV_OK) return r;
    lnv_uidrag_take_in_(ui, NULL);
    told = lnv_uidrag_is_told_(ui, list);
    r = lnv_uidrag_can_move_(ui, d, list);
    /* `row` can be another one now, and if the list is still behind, all of them. */
    if (r == LNV_OK && (!told || lnv_uidrag_is_behind_(ui, list) || (row != LNV_LIST_NO_INDEX && d->changes != changes))) r = LNV_ERR_BUSY;
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, list);
    hooks = lnv_uidrag_rows_(ui, n);
    lnv_vec_init(&buf, ui->alloc, sizeof(LnvUiListRange_), LNV_ALIGNOF(LnvUiListRange_));
    lnv_ui_begin_read_only_(ui);
    r = lnv_uidrag_command_rows_(ui, n, row, &buf, &items);
    lnv_ui_end_read_only_(ui);
    memset(&rows, 0, sizeof(rows));
    hooks->info(ui, n, &rows);
    if (r == LNV_OK && items.range_count > 0u && lnv_uidrag_step_to_(&rows, &items, steps, lines, &to)) {
        r = lnv_uidrag_payload_create_(ui, list, &items, &desc, &p);
    }
    lnv_vec_destroy(&buf);
    if (p == NULL) return r;

    p->by_key = true;
    p->refs++;
    d->own = p;
    d->stage = LNV_UIDRAG_DROPPING_;
    serial = d->serial;
    ui->callback_depth++;
    lnv_uidrag_begin_rows_(ui, d, LNV_LIST_NO_INDEX);
    hooks->info(ui, n, &rows); /* the model may have changed when it was asked for the keys */
    if (p->items.range_count > 0u && lnv_uidrag_step_to_(&rows, &p->items, steps, lines, &to)) {
        LnvUiDropped_ done;
        memset(&done, 0, sizeof(done));
        r = lnv_uidrag_drop_rows_(ui, d, list, to, &done);
        if (done.action != LNV_DRAG_ACTION_NONE) lnv_uidrag_moved_rows_(ui, list, p, done.row, steps > 0);
    }
    if (d->content == p) lnv_uidrag_leave_(ui, d); /* it has been refused, or could not be: the list hears that */
    if (d->serial == serial) lnv_uidrag_tell_source_(ui, d);
    ui->callback_depth--;
    lnv_uidrag_payload_release_(p);
    return r != LNV_OK || lnv_ui_get_node_(ui, list) != NULL ? r : LNV_ERR_STALE_HANDLE;
}

LnvResult lnv_ui_move_selected(LnvUi *ui, LnvNode list, int32_t steps)
{
    const LnvUiNode_ *n;
    const LnvUiPropEntry_ *prop;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_begin_call_(ui);
    if (r != LNV_OK) return r;
    r = lnv_ui_check_mutable_(ui, "lnv_ui_move_selected");
    n = lnv_ui_get_node_(ui, list);
    prop = lnv_uireg_prop_by_id_(ui, LNV_PROP_CAN_REORDER);
    if (r != LNV_OK) {
        /* it has said why */
    } else if (n == NULL) {
        r = lnv_ui_fail_(ui, LNV_ERR_STALE_HANDLE, "lnv_ui_move_selected: the list does not exist");
    } else if (prop == NULL || !lnv_uiprop_is_applicable_(ui, n, prop)) {
        r = lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_move_selected: this control has no canReorder");
    } else if (ui->drag == NULL) {
        r = lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                         "lnv_ui_move_selected: call lnv_app_enable_drag_drop or lnv_ui_enable_drag_drop first");
    } else {
        r = ui->drag->hooks->move_rows(ui, list, LNV_LIST_NO_INDEX, steps, false);
        if (r == LNV_ERR_PRECONDITION) (void)lnv_ui_fail_(ui, r, "lnv_ui_move_selected: canReorder is off");
        if (r == LNV_ERR_BUSY) {
            (void)lnv_ui_fail_(ui, r, "lnv_ui_move_selected: a drag is running, or the list has not taken in a change of its model yet");
        }
    }
    return lnv_ui_end_call_(ui, r);
}
