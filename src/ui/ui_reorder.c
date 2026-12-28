/*
 * Lunivect UI - the rows of ListView, TableView and TreeView and the tabs of TabView in a drag: which ones, where they go, and
 * moving them without a pointer (RFC-0040 §5, §8.2, §8.3).
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <string.h>

#define LNV_UIDRAG_MAX_KEYS_ 4096u /* rows that are found again after LNV_LIST_CHANGE_RESET, as in the selection of a list */
#define LNV_UIDRAG_TRIES_ 4u       /* when a model changes each time it is asked something */

const LnvUiRowsHooks_ *lnv_uidrag_rows_(const LnvUi *ui, const LnvUiNode_ *n)
{
    switch (lnv_ui_kind_(ui, n)) {
    case LNV_WIDGET_LIST_VIEW: return &lnv_uidrag_rows_list_view_;
    case LNV_WIDGET_TABLE_VIEW: return &lnv_uidrag_rows_table_view_;
    case LNV_WIDGET_TREE_VIEW: return &lnv_uidrag_rows_tree_view_;
    case LNV_WIDGET_TAB_VIEW: return &lnv_uidrag_rows_tab_view_;
    default: return NULL;
    }
}

static void lnv_uidrag_info_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, LnvUiRows_ *out)
{
    memset(out, 0, sizeof(*out));
    if (hooks != NULL) hooks->info(ui, n, out);
}

static void lnv_uidrag_read_(LnvUi *ui, LnvNode node, bool again)
{
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, lnv_ui_get_node_(ui, node));
    if (hooks != NULL && hooks->read != NULL) hooks->read(ui, node, again);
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
    const LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    LnvUi *from = p != NULL && p->ui != NULL && p->ui != ui && lnv_uidrag_is_quiet_(p->ui) ? p->ui : NULL;
    LnvNode there = { 0u };
    size_t i;
    if (from != NULL) there = p->items.list; /* `p` may be gone when these are through */
    ui->callback_depth++; /* none of both UIs can be destroyed meanwhile */
    if (from != NULL) from->callback_depth++;
    lnv_w_list_view_catch_up_(ui);
    /* Trees: those that somebody asks about. */
    lnv_uidrag_read_(ui, d->pressed_list, false);
    if (d->landing != NULL) lnv_uidrag_read_(ui, d->landing->node, false);
    for (i = 0u; i < d->asks.count; ++i) lnv_uidrag_read_(ui, LNV_VEC_AT(&d->asks, LnvUiDropAsk_, i)->node, false);
    if (from != NULL) {
        lnv_w_list_view_catch_up_(from);
        lnv_uidrag_read_(from, there, false);
        from->callback_depth--;
        lnv_ui_flush_deferred_destroys_(from);
    }
    ui->callback_depth--; /* the callers have nodes in hand: what is destroyed goes when they are through */
}

/* The page of a tab, as a key; 0: there is none. */
static uint64_t lnv_uidrag_page_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row)
{
    const LnvUiNode_ *page = lnv_ui_get_node_(ui, n->first_child);
    while (page != NULL && row-- > 0u) page = lnv_ui_get_node_(ui, page->next_sibling);
    return page != NULL ? page->self_handle.id : 0u;
}

/* The tab of a page, or LNV_LIST_NO_INDEX: it is not in `n` any more. */
static uint32_t lnv_uidrag_tab_of_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, uint64_t page)
{
    const LnvUiNode_ *c;
    LnvNode node;
    node.id = page;
    c = lnv_ui_get_node_(ui, node);
    return c != NULL && c->parent.id == n->self_handle.id ? hooks->of_node(ui, n, node) : LNV_LIST_NO_INDEX;
}

static uint64_t lnv_uidrag_key_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRows_ *rows, uint32_t row)
{
    const LnvListModel *m = rows->model;
    if (lnv_ui_kind_(ui, n) == LNV_WIDGET_TAB_VIEW) return lnv_uidrag_page_(ui, n, row);
    if (rows->tree != NULL) return row < rows->count ? rows->nodes[row].node_id : 0u; /* the node that the user sees, whatever its place is now */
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
        if (rows.tree != NULL || hooks->bar != NULL) break; /* it is there already: 0 is behind the last one */
        key = lnv_uidrag_key_(ui, n, &rows, place->index);
        if (d->changes != changes) continue;
        place->key = key;
        break;
    }
    lnv_ui_end_read_only_(ui);
}

LnvDropPlace lnv_uidrag_told_(const LnvUi *ui, const LnvUiNode_ *n, const LnvDropPlace *place)
{
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    LnvDropPlace told = *place;
    if (hooks != NULL && hooks->bar != NULL) told.key = 0u;
    return told;
}

/* ==== Ranges ================================================================================= */

/* `ids` NULL: a list. */
static LnvResult lnv_uidrag_new_ranges_(const LnvAllocator *alloc, const uint64_t *ids, const LnvListRange *ranges, uint32_t count,
                                        LnvUiDragRanges_ **out)
{
    size_t bytes = sizeof(LnvUiDragRanges_), list, names;
    LnvUiDragRanges_ *made;
    char *at;
    uint32_t i;
    if (lnv_mul_overflow_size(count, sizeof(LnvListRange), &list) || lnv_add_overflow_size(bytes, list, &bytes) ||
        lnv_mul_overflow_size(ids != NULL ? count : 0u, sizeof(uint64_t), &names) || lnv_add_overflow_size(bytes, names, &bytes)) {
        return LNV_ERR_OVERFLOW;
    }
    made = (LnvUiDragRanges_ *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvUiDragRanges_));
    if (made == NULL) return LNV_ERR_OUT_OF_MEMORY;
    made->alloc = alloc;
    made->refs = 1u;
    made->range_count = count;
    made->count = 0u;
    made->ids = ids != NULL ? count : 0u;
    at = (char *)(made + 1);
    if (names > 0u) memcpy(at, ids, names);
    if (list > 0u) memcpy(at + names, ranges, list);
    for (i = 0u; i < count; ++i) made->count += ranges[i].count;
    *out = made;
    return LNV_OK;
}

void lnv_uidrag_release_ranges_(LnvUiDragRanges_ *r)
{
    if (r == NULL || --r->refs > 0u) return;
    lnv_free(r->alloc, r, sizeof(*r) + (size_t)r->range_count * sizeof(LnvListRange) + (size_t)r->ids * sizeof(uint64_t),
             LNV_ALIGNOF(LnvUiDragRanges_));
}

/* The rows of `p`, `*out_count` ranges in ascending order; NULL: none. */
static const LnvListRange *lnv_uidrag_ranges_(const LnvUiDragPayload_ *p, uint32_t *out_count)
{
    const LnvUiDragRanges_ *r = p->ranges;
    *out_count = r != NULL ? r->range_count : 0u;
    return *out_count > 0u ? (const LnvListRange *)(const void *)((const char *)(r + 1) + (size_t)r->ids * sizeof(uint64_t)) : NULL;
}

void lnv_uidrag_set_ranges_(LnvUiDragPayload_ *p, LnvUiDragRanges_ *ranges)
{
    lnv_uidrag_release_ranges_(p->ranges);
    p->ranges = ranges;
    if (p->tree != NULL) {
        p->items.ids = ranges != NULL ? (const uint64_t *)(const void *)(ranges + 1) : NULL;
        p->items.count = ranges != NULL ? ranges->range_count : 0u;
        return;
    }
    p->items.ranges = lnv_uidrag_ranges_(p, &p->items.range_count);
    if (p->items.ids == NULL) p->items.count = ranges != NULL ? ranges->count : 0u;
}

/* What an event has been given is a part of these; NULL: of the payload, or nothing. */
static LnvUiDragRanges_ *lnv_uidrag_ranges_of_(const LnvUiDragPayload_ *p, const LnvDragItems *lent)
{
    const void *first = p->tree != NULL ? (const void *)lent->ids : (const void *)lent->ranges;
    return first != NULL ? (LnvUiDragRanges_ *)(void *)((char *)(uintptr_t)first - sizeof(LnvUiDragRanges_)) : NULL;
}

LnvDragItems lnv_uidrag_lend_(LnvUiDragPayload_ *p)
{
    LnvUiDragRanges_ *r = lnv_uidrag_ranges_of_(p, &p->items);
    p->refs++;
    if (r != NULL) r->refs++;
    return p->items;
}

void lnv_uidrag_give_back_(LnvUiDragPayload_ *p, const LnvDragItems *lent)
{
    lnv_uidrag_release_ranges_(lnv_uidrag_ranges_of_(p, lent));
    lnv_uidrag_payload_release_(p);
}

/* Which of the ranges of `p` has `row`; UINT32_MAX: none. */
static uint32_t lnv_uidrag_range_of_(const LnvUiDragPayload_ *p, uint32_t row)
{
    uint32_t lo = 0u, hi;
    const LnvListRange *ranges = lnv_uidrag_ranges_(p, &hi);
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        const LnvListRange *r = &ranges[mid];
        if (row < r->first) hi = mid;
        else if (row - r->first < r->count) return mid;
        else lo = mid + 1u;
    }
    return UINT32_MAX;
}

bool lnv_uidrag_has_row_(const LnvUi *ui, const LnvUiDragPayload_ *p, const LnvUiNode_ *n, uint32_t row)
{
    return p != NULL && p->ui == ui && p->items.list.id == n->self_handle.id && lnv_uidrag_range_of_(p, row) != UINT32_MAX;
}

/* ==== The nodes of a tree ==================================================================== */

/* The row of a node, or LNV_LIST_NO_INDEX: it is not in the tree, or something above it is closed. */
static uint32_t lnv_uidrag_find_node_(const LnvUiRows_ *rows, uint64_t id)
{
    uint32_t row = 0u;
    if (id == LNV_TREE_ROOT_ID) return LNV_LIST_NO_INDEX;
    while (row < rows->count && rows->nodes[row].node_id != id) row++;
    return row < rows->count ? row : LNV_LIST_NO_INDEX;
}

/* The row that `row` is directly below, or LNV_LIST_NO_INDEX: the root. */
static uint32_t lnv_uidrag_parent_(const LnvUiRows_ *rows, uint32_t row)
{
    const uint32_t depth = rows->nodes[row].depth;
    while (depth > 0u && row > 0u) {
        if (rows->nodes[--row].depth < depth) return row;
    }
    return LNV_LIST_NO_INDEX;
}

/* The first row that is not below `row` any more, or the number of rows. */
static uint32_t lnv_uidrag_behind_(const LnvUiRows_ *rows, uint32_t row)
{
    const uint32_t depth = rows->nodes[row].depth;
    do row++;
    while (row < rows->count && rows->nodes[row].depth > depth);
    return row;
}

/* The child of the same parent that comes next, or comes before; LNV_LIST_NO_INDEX: none. */
static uint32_t lnv_uidrag_sibling_(const LnvUiRows_ *rows, uint32_t row, bool next)
{
    const uint32_t depth = rows->nodes[row].depth;
    if (next) {
        row = lnv_uidrag_behind_(rows, row);
        return row < rows->count && rows->nodes[row].depth == depth ? row : LNV_LIST_NO_INDEX;
    }
    while (row > 0u && rows->nodes[row - 1u].depth > depth) row--;
    return row > 0u && rows->nodes[row - 1u].depth == depth ? row - 1u : LNV_LIST_NO_INDEX;
}

/* In front of `row`, or behind it and all that is below it. */
static void lnv_uidrag_beside_(const LnvUiRows_ *rows, uint32_t row, bool behind, LnvDropPlace *out)
{
    const uint32_t parent = lnv_uidrag_parent_(rows, row);
    const uint32_t next = behind ? lnv_uidrag_sibling_(rows, row, true) : row;
    out->where = LNV_DROP_BEFORE;
    out->parent = parent != LNV_LIST_NO_INDEX ? rows->nodes[parent].node_id : LNV_TREE_ROOT_ID;
    out->index = rows->nodes[row].pos_in_set - (behind ? 0u : 1u);
    out->key = next != LNV_LIST_NO_INDEX ? rows->nodes[next].node_id : 0u;
}

/* Of `ids` those that are in view, from top to bottom, without what is below another one of them; NULL if there is none. */
static LnvResult lnv_uidrag_find_nodes_(const LnvUi *ui, const LnvUiRows_ *rows, const uint64_t *ids, uint32_t count, LnvUiDragRanges_ **out)
{
    LnvHashMapU64 wanted;
    LnvVec found, ranges;
    LnvResult r = LNV_OK;
    uint32_t i;
    *out = NULL;
    lnv_hashmap_u64_init(&wanted, ui->alloc);
    lnv_vec_init(&found, ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    lnv_vec_init(&ranges, ui->alloc, sizeof(LnvListRange), LNV_ALIGNOF(LnvListRange));
    for (i = 0u; r == LNV_OK && i < count; ++i) r = lnv_hashmap_u64_set(&wanted, ids[i], 1u);
    for (i = 0u; r == LNV_OK && i < rows->count && lnv_hashmap_u64_count(&wanted) > 0u;) {
        uint64_t id = rows->nodes[i].node_id, dummy;
        LnvListRange one;
        if (!lnv_hashmap_u64_remove(&wanted, id, &dummy)) {
            i++;
            continue;
        }
        one.first = i;
        i = lnv_uidrag_behind_(rows, i);
        one.count = i - one.first;
        r = lnv_vec_push(&found, &id);
        if (r == LNV_OK) r = lnv_vec_push(&ranges, &one);
    }
    if (r == LNV_OK && found.count > 0u) {
        r = lnv_uidrag_new_ranges_(ui->alloc, LNV_VEC_AT(&found, uint64_t, 0u), LNV_VEC_AT(&ranges, LnvListRange, 0u), (uint32_t)found.count, out);
    }
    lnv_hashmap_u64_destroy(&wanted);
    lnv_vec_destroy(&found);
    lnv_vec_destroy(&ranges);
    return r;
}

LnvResult lnv_uidrag_make_ranges_(const LnvUi *ui, const LnvUiNode_ *n, const LnvDragItems *items, LnvUiDragRanges_ **out)
{
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    LnvUiRows_ rows;
    *out = NULL;
    if (items->ranges != NULL) return lnv_uidrag_new_ranges_(ui->alloc, NULL, items->ranges, items->range_count, out);
    if (hooks == NULL || items->ids == NULL) return LNV_OK;
    lnv_uidrag_info_(ui, n, hooks, &rows);
    return lnv_uidrag_find_nodes_(ui, &rows, items->ids, items->count, out);
}

const LnvTreeModel *lnv_uidrag_tree_of_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    LnvUiRows_ rows;
    if (hooks == NULL) return NULL;
    lnv_uidrag_info_(ui, n, hooks, &rows);
    return rows.tree;
}

/* `row`, or something above it, is one of the nodes in `p`, which come from another view of the same tree. */
static bool lnv_uidrag_is_inside_(const LnvUiRows_ *rows, uint32_t row, const LnvUiDragPayload_ *p)
{
    uint32_t i;
    if (p == NULL || p->tree != rows->tree) return false;
    for (; row != LNV_LIST_NO_INDEX; row = lnv_uidrag_parent_(rows, row)) {
        for (i = 0u; i < p->items.count; ++i) {
            if (p->items.ids[i] == rows->nodes[row].node_id) return true;
        }
    }
    return false;
}

bool lnv_uidrag_is_into_itself_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiDragPayload_ *p, const LnvDropPlace *place)
{
    LnvUiRows_ rows;
    if (p == NULL || p->tree == NULL || place->where == LNV_DROP_CONTROL) return false;
    lnv_uidrag_info_(ui, n, lnv_uidrag_rows_(ui, n), &rows);
    return rows.tree == p->tree &&
           lnv_uidrag_is_inside_(&rows, lnv_uidrag_find_node_(&rows, place->where == LNV_DROP_ON ? place->key : place->parent), p);
}

/* After the rows of a tree have been read again: where the places of `e` are now. */
static void lnv_uidrag_follow_node_(const LnvUiRows_ *rows, LnvUiDropAsk_ *e)
{
    LnvDropPlace *at = &e->place, now;
    uint32_t row = lnv_uidrag_find_node_(rows, at->key != 0u ? at->key : at->parent);
    if (at->where == LNV_DROP_CONTROL || at->index == LNV_LIST_NO_INDEX) return;
    if (at->key != 0u && row != LNV_LIST_NO_INDEX) {
        lnv_uidrag_beside_(rows, row, false, &now);
        if (at->where == LNV_DROP_ON || now.parent == at->parent) {
            at->index = now.index;
            at->parent = now.parent;
            return;
        }
    } else if (at->key == 0u && at->parent == LNV_TREE_ROOT_ID) {
        at->index = rows->count > 0u ? rows->nodes[0].set_size : 0u;
        return;
    } else if (at->key == 0u && row != LNV_LIST_NO_INDEX && (rows->nodes[row].expanded || !rows->nodes[row].has_children)) {
        at->index = row + 1u < rows->count && rows->nodes[row + 1u].depth > rows->nodes[row].depth ? rows->nodes[row + 1u].set_size : 0u;
        return;
    }
    at->index = LNV_LIST_NO_INDEX;
    at->key = 0u;
    e->action = LNV_DRAG_ACTION_NONE;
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
        row = lnv_uidrag_row_at_(ui, n, hooks, child, lnv_uiev_vp_to_local_(ui, n, pos));
        lnv_ui_end_read_only_(ui->self_mut);
        return lnv_uidrag_has_row_(ui, p, n, row);
    }
    /* A control of the application tells it by what a drag from there would take. */
    lnv_vec_init(&buf, ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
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

/* `hit` is in the page of a tab, and not on the tab itself. */
static bool lnv_uidrag_is_page_(const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, LnvNode hit)
{
    return hooks->bar != NULL && hit.id != n->self_handle.id;
}

/* The row that a press on `hit` would drag: for the node that is pressed, the row that it was then. */
static uint32_t lnv_uidrag_row_pressed_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, LnvNode hit, LnvVec2 at)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    uint32_t row;
    if (hit.id == d->pressed_hit.id && d->pressed_list.id == n->self_handle.id) return d->pressed_row;
    if (lnv_uidrag_is_page_(n, hooks, hit)) return LNV_LIST_NO_INDEX;
    row = lnv_uidrag_row_at_(ui, n, hooks, hit, at);
    return row != LNV_LIST_NO_INDEX && hooks->button != NULL && hooks->button(ui, n, row, at) ? LNV_LIST_NO_INDEX : row;
}

void lnv_uidrag_hook_pressed_(LnvUi *ui, const LnvUiPointerTrack_ *tr)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, tr->pressed_node);
    const LnvUiRowsHooks_ *hooks = NULL;
    LnvVec2 at;
    uint32_t tries;
    if (d->own != NULL) return; /* that has its own row */
    while (n != NULL && ((hooks = lnv_uidrag_rows_(ui, n)) == NULL || lnv_uidrag_is_page_(n, hooks, tr->pressed_node))) {
        n = lnv_ui_get_node_(ui, n->parent);
    }
    d->pressed_hit = tr->pressed_node;
    d->pressed_list.id = 0u;
    if (n == NULL) return;
    lnv_ui_begin_read_only_(ui);
    at = lnv_uiev_vp_to_local_(ui, n, tr->down_pos);
    d->pressed_row = lnv_uidrag_row_pressed_(ui, n, hooks, tr->pressed_node, at);
    d->pressed_list = n->self_handle;
    for (tries = 0u; tries < LNV_UIDRAG_TRIES_; ++tries) {
        uint32_t changes = d->changes;
        LnvUiRows_ rows;
        memset(&rows, 0, sizeof(rows));
        hooks->info(ui, n, &rows);
        d->pressed_key = lnv_uidrag_key_(ui, n, &rows, d->pressed_row);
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

typedef char lnv_uidrag_ranges_fit_[sizeof(LnvUiListRange_) == sizeof(LnvListRange) && sizeof(LnvListRange) == sizeof(uint64_t) ? 1 : -1];

/* The rows in `buf` (LnvUiListRange_; of a tree each by itself, from top to bottom) are what `out` says about the control `n`: `buf` has
 * the ranges, or the ids, as long as `out` is used. */
static void lnv_uidrag_fill_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, LnvVec *buf, LnvDragItems *out)
{
    LnvUiRows_ rows;
    lnv_uidrag_info_(ui, n, hooks, &rows);
    if (rows.tree != NULL) {
        uint32_t end = 0u;
        size_t i;
        for (i = 0u; i < buf->count; ++i) {
            uint32_t row = LNV_VEC_AT(buf, LnvUiListRange_, i)->start;
            uint64_t id;
            if (row < end || row >= rows.count) continue; /* it goes with the one that it is below */
            id = rows.nodes[row].node_id;
            memcpy(lnv_vec_at(buf, out->count++), &id, sizeof(id));
            end = lnv_uidrag_behind_(&rows, row);
        }
        out->ids = out->count > 0u ? LNV_VEC_AT(buf, uint64_t, 0u) : NULL;
    } else {
        out->count = lnv_uidrag_sort_out_(buf);
        out->range_count = (uint32_t)buf->count;
        out->ranges = LNV_VEC_AT(buf, LnvListRange, 0u);
    }
    out->ui = ui->self_mut;
    out->list = n->self_handle;
}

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
        if (hooks != NULL && lnv_uidrag_is_page_(n, hooks, hit)) hooks = NULL;
        at = lnv_uiev_vp_to_local_(ui, n, pos);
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
                lnv_uidrag_fill_(ui, n, hooks, buf, out);
                if (out_row != NULL) *out_row = row;
            }
            break;
        }
        if (cls->resolved_cb.drag_items != NULL) {
            LnvWidgetSelf self;
            bool found;
            lnv_ui_self_(ui, n, cls, LNV_UI_CB_(drag_items), &self);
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
            LnvVec2 at = lnv_uiev_vp_to_local_(ui, n, pos);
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

/* The nodes are children of the same parent, one after the other. */
static bool lnv_uidrag_is_block_(const LnvUiRows_ *rows, const LnvListRange *ranges, uint32_t count)
{
    uint32_t i;
    for (i = 1u; i < count; ++i) {
        if (ranges[i].first != ranges[i - 1u].first + ranges[i - 1u].count ||
            rows->nodes[ranges[i].first].depth != rows->nodes[ranges[0].first].depth) {
            return false;
        }
    }
    return true;
}

bool lnv_uidrag_stays_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiDragPayload_ *p, const LnvDropPlace *place)
{
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    uint32_t count;
    const LnvListRange *r = lnv_uidrag_ranges_(p, &count);
    LnvUiRows_ rows;
    LnvDropPlace first;
    if (place->where != LNV_DROP_BEFORE || count == 0u || hooks == NULL) return false;
    if (p->tree == NULL) return count == 1u && place->index >= r->first && place->index - r->first <= r->count;
    lnv_uidrag_info_(ui, n, hooks, &rows);
    if (!lnv_uidrag_is_block_(&rows, r, count)) return false;
    lnv_uidrag_beside_(&rows, r->first, false, &first);
    return place->parent == first.parent && place->index >= first.index && place->index - first.index <= count;
}

static uint32_t lnv_uidrag_places_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *prop = lnv_uireg_prop_by_id_(ui, LNV_PROP_DROP_PLACES);
    LnvValue v;
    if (prop == NULL || !lnv_uiprop_is_applicable_(ui, n, prop)) return LNV_PROP_DROP_PLACES_BEFORE;
    (void)lnv_uiprop_eval_(ui, n, prop, &v);
    return v.type == LNV_VALUE_ENUM ? v.u.bits : LNV_PROP_DROP_PLACES_BEFORE;
}

/* The place at `at`, which is inside `rows->area`, in a tree with rows. */
static bool lnv_uidrag_tree_place_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, const LnvUiRows_ *rows,
                                   const LnvUiDragPayload_ *p, uint32_t places, LnvVec2 at, LnvDropPlace *out, LnvRect *out_mark)
{
    const LnvWtvRow_ *v = rows->nodes;
    const LnvRect a = rows->area;
    const bool mirrored = n->layout_cache.direction == 2u, here = p != NULL && p->ui == ui && p->items.list.id == n->self_handle.id;
    uint32_t row = hooks->at(ui, n, at), line, depth;
    float lead, y;
    if (row >= rows->count) { /* below all of them: the end of the first level */
        if (places == LNV_PROP_DROP_PLACES_ON) return true;
        line = rows->count;
        depth = 0u;
        for (row = rows->count - 1u; v[row].depth > 0u;) row--;
        lnv_uidrag_beside_(rows, row, true, out);
    } else {
        const LnvRect r = hooks->rect(ui, n, row);
        const uint32_t range = here ? lnv_uidrag_range_of_(p, row) : UINT32_MAX;
        float t = (at.y - r.y) / fmaxf(r.h, 1.0f);
        uint32_t deepest;
        if (range != UINT32_MAX) { /* into itself: around the whole of it */
            uint32_t count, top = lnv_uidrag_ranges_(p, &count)[range].first;
            if (places == LNV_PROP_DROP_PLACES_ON) return false;
            if (row != top) t = 1.0f;
            row = top;
        } else if (places == LNV_PROP_DROP_PLACES_ON || (places == LNV_PROP_DROP_PLACES_BOTH && t >= 0.25f && t < 0.75f)) {
            lnv_uidrag_beside_(rows, row, false, out);
            out->where = LNV_DROP_ON;
            *out_mark = lnv_rect_intersect(r, a);
            return here || !lnv_uidrag_is_inside_(rows, row, p);
        }
        depth = deepest = v[row].depth;
        if (t < 0.5f) {
            line = row;
            lnv_uidrag_beside_(rows, row, false, out);
        } else {
            line = lnv_uidrag_behind_(rows, row);
            if (range == UINT32_MAX && line > row + 1u) { /* it is open: in front of its first child */
                line = row + 1u;
                depth++;
                lnv_uidrag_beside_(rows, line, false, out);
            } else { /* below the last child of a node, further left means further out */
                const uint32_t lowest = line < rows->count ? v[line].depth : 0u;
                const float x = (mirrored ? a.x + a.w - at.x : at.x - a.x) - LNV_W_TREE_LEAD_;
                const float level = floorf(fmaxf(x, 0.0f) / fmaxf(rows->indent, 1.0f));
                if (range == UINT32_MAX && v[row].expanded) deepest++; /* open, but there is nothing in it */
                deepest = level < (float)deepest ? (uint32_t)level : deepest;
                if (deepest < lowest) deepest = lowest;
                if (deepest > depth) {
                    out->where = LNV_DROP_BEFORE;
                    out->parent = v[row].node_id;
                } else {
                    for (; depth > deepest; --depth) row = lnv_uidrag_parent_(rows, row);
                    lnv_uidrag_beside_(rows, row, true, out);
                }
                depth = deepest;
            }
        }
    }
    if (!here && lnv_uidrag_is_inside_(rows, lnv_uidrag_find_node_(rows, out->parent), p)) return false;
    y = line < rows->count ? hooks->rect(ui, n, line).y : hooks->rect(ui, n, rows->count - 1u).y + hooks->rect(ui, n, rows->count - 1u).h;
    lead = fminf(LNV_W_TREE_LEAD_ + (float)depth * rows->indent, a.w * 0.75f);
    *out_mark = lnv_rect(mirrored ? a.x : a.x + lead, fmaxf(a.y, fminf(y, a.y + a.h)), a.w - lead, 0.0f);
    return true;
}

/* Visual position and pinned/unpinned group range [out_lo, out_hi) for a TabView page index. */
static void lnv_uidrag_tab_group_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t page_idx,
                                  uint32_t *out_vis, uint32_t *out_lo, uint32_t *out_hi)
{
    const uint32_t pin_cnt = lnv_w_tab_view_pinned_count_(ui, n);
    const uint32_t vis = lnv_w_tab_view_page_to_visual_(ui, n, page_idx);
    *out_vis = vis;
    if (vis < pin_cnt) {
        *out_lo = 0u;
        *out_hi = pin_cnt;
    } else {
        *out_lo = pin_cnt;
        *out_hi = n->child_count;
    }
}

/* The place of the tab in `p` at `at`: the gap that is nearest to it, and not to the pointer. The others count where they are without the
 * drag, or they would move to and fro. Reorder stays strictly within the dragged tab's group (pinned vs unpinned). */
static bool lnv_uidrag_tab_place_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, const LnvUiRows_ *rows,
                                  const LnvUiDragPayload_ *p, LnvVec2 at, LnvDropPlace *out, LnvRect *out_mark, bool *out_own_mark)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    const uint32_t row = p->items.ranges[0].first;
    const bool mirrored = rows->horizontal && n->layout_cache.direction == 2u, itself = (d->flags & LNV_UI_DRAG_NO_PREVIEW) != 0u;
    const uint32_t first_pg = lnv_w_tab_view_visual_to_page_(ui, n, 0u);
    const LnvRect a = rows->area, r = hooks->rect(ui, n, row), first = hooks->rect(ui, n, first_pg);
    const float ext = rows->horizontal ? r.w : r.h, from = rows->horizontal ? a.x : a.y, size = rows->horizontal ? a.w : a.h;
    float start = (rows->horizontal ? at.x : at.y) - (itself ? rows->horizontal ? d->hotspot.x : d->hotspot.y : ext * 0.5f);
    float before_grp = 0.0f, grp_ext = 0.0f, before, best = INFINITY, gap = 0.0f, line;
    uint32_t row_vis = 0u, grp_lo = 0u, grp_hi = rows->count, v;
    lnv_uidrag_tab_group_(ui, n, row, &row_vis, &grp_lo, &grp_hi);
    for (v = 0u; v < grp_hi; ++v) {
        const LnvRect t = hooks->rect(ui, n, lnv_w_tab_view_visual_to_page_(ui, n, v));
        const float w = rows->horizontal ? t.w : t.h;
        if (v < grp_lo) before_grp += w;
        else grp_ext += w;
    }
    start = fmaxf(from, fminf(start, from + size - ext));
    line = mirrored ? first.x + first.w - start - ext : start - (rows->horizontal ? first.x : first.y); /* from the first one on */
    if (grp_lo > 0u || grp_hi < rows->count) {
        line = fmaxf(before_grp, fminf(line, before_grp + fmaxf(0.0f, grp_ext - ext)));
        start = mirrored ? (first.x + first.w - line - ext) : ((rows->horizontal ? first.x : first.y) + line);
        start = fmaxf(from, fminf(start, from + size - ext));
    }
    out->where = LNV_DROP_BEFORE;
    before = before_grp;
    for (v = grp_lo; v <= grp_hi; ++v) { /* `before`: as much is in front of visual tab `v` when the dragged one is not there */
        const float off = fabsf(line - before);
        const uint32_t pg = v < grp_hi ? lnv_w_tab_view_visual_to_page_(ui, n, v) : 0u;
        const LnvRect t = v < grp_hi ? hooks->rect(ui, n, pg) : first;
        if (v == row_vis) continue;
        if (off < best) {
            best = off;
            if (v == row_vis + 1u) {
                out->index = row;
                gap = before;
            } else if (v < row_vis) {
                out->index = pg;
                gap = before;
            } else if (v < grp_hi) {
                out->index = pg;
                gap = before + ext;
            } else {
                out->index = lnv_w_tab_view_visual_to_page_(ui, n, grp_hi - 1u) + 1u;
                gap = before + ext;
            }
        }
        if (v < grp_hi) before += rows->horizontal ? t.w : t.h;
    }
    out->key = lnv_uidrag_page_(ui, n, out->index);
    if (itself) {
        *out_mark = rows->horizontal ? lnv_rect(start, r.y, r.w, r.h) : lnv_rect(r.x, start, r.w, r.h);
        *out_own_mark = true;
    } else if (rows->horizontal) {
        *out_mark = lnv_rect(mirrored ? first.x + first.w - gap : first.x + gap, r.y, 0.0f, r.h);
    } else {
        *out_mark = lnv_rect(r.x, first.y + gap, r.w, 0.0f);
    }
    return true;
}

void lnv_uidrag_lift_(LnvUi *ui, LnvUiDrag_ *d)
{
    const LnvUiDragPayload_ *p = d->own;
    const LnvUiNode_ *n = p->follows ? lnv_ui_get_node_(ui, p->items.list) : NULL;
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    const LnvUiDropAsk_ *e = d->over && (d->flags & LNV_UI_DRAG_NO_PREVIEW) != 0u ? lnv_uidrag_ask_of_(d, p->items.list) : NULL;
    uint32_t count, row = LNV_LIST_NO_INDEX, to = 0u;
    const LnvListRange *ranges = lnv_uidrag_ranges_(p, &count);
    float at = 0.0f;
    if (hooks == NULL || hooks->bar == NULL) return;
    if (e != NULL && count > 0u && e->place.where == LNV_DROP_BEFORE) {
        LnvUiRows_ rows;
        lnv_uidrag_info_(ui, n, hooks, &rows);
        row = ranges[0].first;
        to = e->action != LNV_DRAG_ACTION_NONE ? e->place.index : row; /* refused there: nobody makes room */
        at = rows.horizontal ? e->mark.x : e->mark.y;
    }
    if (d->head.lift_row == row && d->lift_to == to && d->lift_at == at) return;
    d->head.lift_row = row;
    d->lift_to = to;
    d->lift_at = at;
    lnv_ui_mark_node_dirty_handle_(ui, p->items.list, LNV_UI_DIRTY_RENDER);
}

LnvVec2 lnv_uidrag_hook_shift_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    const uint32_t up = d->head.lift_row;
    uint32_t up_vis = 0u, grp_lo = 0u, grp_hi = 0u, row_vis, to_vis;
    LnvUiRows_ rows;
    LnvRect r;
    float by = 0.0f;
    if (hooks == NULL) return lnv_vec2(0.0f, 0.0f);
    r = hooks->rect(ui, n, up);
    lnv_uidrag_info_(ui, n, hooks, &rows);
    lnv_uidrag_tab_group_(ui, n, up, &up_vis, &grp_lo, &grp_hi);
    row_vis = lnv_w_tab_view_page_to_visual_(ui, n, row);
    if (d->lift_to == up) {
        to_vis = up_vis;
    } else if (d->lift_to < n->child_count) {
        uint32_t cand = lnv_w_tab_view_page_to_visual_(ui, n, d->lift_to);
        to_vis = (cand >= grp_lo && cand < grp_hi) ? cand : grp_hi;
    } else {
        to_vis = grp_hi;
    }
    if (row == up) by = d->lift_at - (rows.horizontal ? r.x : r.y);
    else if (row_vis >= grp_lo && row_vis < grp_hi && (row_vis > up_vis) != (row_vis >= to_vis)) {
        by = rows.horizontal ? r.w : r.h; /* between the two, within the same group */
    }
    if (row_vis > up_vis) by = -by;
    if (row != up && rows.horizontal && n->layout_cache.direction == 2u) by = -by;
    return rows.horizontal ? lnv_vec2(by, 0.0f) : lnv_vec2(0.0f, by);
}

static bool lnv_uidrag_rows_place_now_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks,
                                       const LnvUiDragPayload_ *p, LnvVec2 at, LnvDropPlace *out, LnvRect *out_mark, bool *out_own_mark)
{
    uint32_t places = lnv_uidrag_places_(ui, n), row;
    LnvUiRows_ rows;
    bool sideways, mirrored, after;
    LnvRect r, a;
    float t;
    memset(&rows, 0, sizeof(rows));
    hooks->info(ui, n, &rows);
    if (rows.count == 0u) return true;
    if (rows.sticky_top > 0.0f && at.y < rows.sticky_top) return false; /* RFC-0050 §3.7: stuck header is not a drop target */
    a = rows.area;
    at = lnv_vec2(fmaxf(a.x, fminf(at.x, a.x + a.w)), fmaxf(a.y, fminf(at.y, a.y + a.h)));
    if (rows.tree != NULL) return lnv_uidrag_tree_place_(ui, n, hooks, &rows, p, places, at, out, out_mark);
    if (hooks->bar != NULL) {
        return !lnv_uidrag_is_reorder_(ui, p, n) || lnv_uidrag_tab_place_(ui, n, hooks, &rows, p, at, out, out_mark, out_own_mark);
    }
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
                out->key = lnv_uidrag_key_(ui, n, &rows, row);
                *out_mark = lnv_rect_intersect(r, a);
                return true;
            }
            if (places == LNV_PROP_DROP_PLACES_ON) return false; /* into itself */
        }
    }
    after = t >= 0.5f;
    out->where = LNV_DROP_BEFORE;
    out->index = row + (after ? 1u : 0u);
    out->key = lnv_uidrag_key_(ui, n, &rows, out->index);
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
                            LnvVec2 at, LnvDropPlace *out, LnvRect *out_mark, bool *out_own_mark)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    const LnvDropPlace nowhere = *out;
    const LnvRect all = *out_mark;
    uint32_t tries;
    for (tries = 0u; tries < LNV_UIDRAG_TRIES_; ++tries) {
        uint32_t changes = d->changes;
        bool fits;
        *out_own_mark = false;
        fits = lnv_uidrag_rows_place_now_(ui, n, hooks, p, at, out, out_mark, out_own_mark);
        if (d->changes == changes) return fits;
        *out = nowhere;
        *out_mark = all;
    }
    *out_own_mark = false;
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
    pressed = lnv_uidrag_key_(ui, n, &rows, d->pressed_row);
    for (i = 0u; d->changes == changes && i < p->items.range_count; ++i) {
        for (k = 0u; d->changes == changes && k < p->items.ranges[i].count; ++k) {
            uint64_t key = lnv_uidrag_key_(ui, n, &rows, p->items.ranges[i].first + k);
            (void)lnv_vec_push(out, &key);
        }
    }
    if (d->changes != changes) return false;
    if (!p->by_key) d->pressed_key = pressed;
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
    if (!p->by_key) { /* else a pointer can be down all the same, and is about to drag what it has pressed */
        d->pressed_list = p->items.list;
        d->pressed_row = row;
        d->pressed_key = 0u;
    }
    d->rows_lost = false;
    if (hooks == NULL || p->items.count == 0u) return;
    p->follows = true;
    lnv_uidrag_info_(ui, n, hooks, &rows);
    if (rows.tree != NULL) {
        uint32_t i;
        if (!p->by_key) d->pressed_key = lnv_uidrag_key_(ui, n, &rows, row);
        for (i = 0u; i < p->items.count; ++i) {
            if (lnv_vec_push(&p->keys, &p->items.ids[i]) == LNV_OK) continue;
            p->keys.count = 0u; /* then only those are found again that are there all the time */
            break;
        }
        return;
    }
    if (hooks->bar != NULL) {
        const uint64_t page = lnv_uidrag_page_(ui, n, p->items.ranges[0].first);
        if (!p->by_key) d->pressed_key = page;
        (void)lnv_vec_push(&p->keys, &page); /* without memory: it is lost when anything changes */
        return;
    }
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
        if (lnv_uidrag_new_ranges_(ui->alloc, NULL, LNV_VEC_AT(v, LnvListRange, 0u), (uint32_t)v->count, &ranges) != LNV_OK) ranges = NULL;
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
        if (!p->by_key) d->pressed_row = all ? pressed : LNV_LIST_NO_INDEX;
    }
    lnv_vec_destroy(&found);
    lnv_uidrag_payload_release_(p);
}

/* The row that was pressed has another number, or has gone. */
static void lnv_uidrag_follow_pressed_(LnvUi *ui, LnvUiDrag_ *d, LnvNode list, const LnvListChange *c)
{
    if (d->pressed_list.id != list.id || d->pressed_row == LNV_LIST_NO_INDEX) return;
    if (c == NULL) d->pressed_key = 0u; /* what another model calls so is something else */
    if (c != NULL && c->kind == LNV_LIST_CHANGE_INSERT) {
        if (d->pressed_row >= c->index) d->pressed_row += c->count;
    } else if (c != NULL && c->kind == LNV_LIST_CHANGE_MOVE) {
        d->pressed_row = lnv_wlv_map_move_index_(d->pressed_row, c->index, c->count, c->to_index);
    } else if (c != NULL && c->kind == LNV_LIST_CHANGE_REMOVE) {
        if (d->pressed_row >= c->index) d->pressed_row = d->pressed_row - c->index < c->count ? LNV_LIST_NO_INDEX : d->pressed_row - c->count;
    } else {
        d->pressed_row = LNV_LIST_NO_INDEX;
        /* For the drag of a pointer lnv_uidrag_find_again_ does it. */
        if (c != NULL && (d->own == NULL || d->own->by_key) && d->pressed_key != 0u && lnv_uidrag_pressed_(ui, list) != NULL) {
            uint32_t tries, row = LNV_LIST_NO_INDEX;
            for (tries = 0u; tries < LNV_UIDRAG_TRIES_ && !lnv_uidrag_find_key_(ui, d, list, d->pressed_key, &row); ++tries) {}
            d->pressed_row = row;
        }
    }
    if (d->pressed_row == LNV_LIST_NO_INDEX) d->parts_made = false;
}

/* The tree has read its rows again, or a node has been opened or closed. Nodes keep their ids, and the model is not asked. */
static void lnv_uidrag_tree_changed_(LnvUi *ui, LnvUiDrag_ *d, LnvNode list)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, list);
    LnvUiDragPayload_ *p = d->own;
    LnvUiDragRanges_ *ranges = NULL;
    LnvUiRows_ rows;
    size_t i;
    lnv_uidrag_info_(ui, n, lnv_uidrag_rows_(ui, n), &rows);
    d->changes++;
    for (i = 0u; i < d->asks.count; ++i) {
        LnvUiDropAsk_ *e = LNV_VEC_AT(&d->asks, LnvUiDropAsk_, i);
        if (e->node.id == list.id) lnv_uidrag_follow_node_(&rows, e);
    }
    if (d->landing != NULL && d->landing->node.id == list.id) lnv_uidrag_follow_node_(&rows, d->landing);
    if (d->pressed_list.id == list.id && d->pressed_key != 0u) d->pressed_row = lnv_uidrag_find_node_(&rows, d->pressed_key);
    if (p == NULL || p->items.list.id != list.id || p->given) return;
    d->parts_made = false; /* it may be about the node in the picture */
    if (p->keys.count > 0u) (void)lnv_uidrag_find_nodes_(ui, &rows, LNV_VEC_AT(&p->keys, uint64_t, 0u), (uint32_t)p->keys.count, &ranges);
    else (void)lnv_uidrag_find_nodes_(ui, &rows, p->items.ids, p->items.count, &ranges);
    lnv_uidrag_set_ranges_(p, ranges);
    d->rows_lost = ranges == NULL;
}

static void lnv_uidrag_follow_tab_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, LnvDropPlace *at)
{
    uint32_t row;
    if (at->where == LNV_DROP_CONTROL) return;
    row = lnv_uidrag_tab_of_(ui, n, hooks, at->key);
    if (row != LNV_LIST_NO_INDEX) {
        at->index = row;
        return;
    }
    /* It is the end, or that page has gone, and the one behind it is there now. */
    if (at->key == 0u || at->index > n->child_count) at->index = n->child_count;
    at->key = lnv_uidrag_page_(ui, n, at->index);
}

/* Pages have come, gone or moved. */
static void lnv_uidrag_tabs_changed_(LnvUi *ui, LnvUiDrag_ *d, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks)
{
    LnvUiDragPayload_ *p = d->own;
    LnvUiDragRanges_ *ranges = NULL;
    LnvListRange now = { LNV_LIST_NO_INDEX, 1u };
    const uint64_t list = n->self_handle.id;
    uint32_t was;
    size_t i;
    d->changes++;
    for (i = 0u; i < d->asks.count; ++i) {
        LnvUiDropAsk_ *e = LNV_VEC_AT(&d->asks, LnvUiDropAsk_, i);
        if (e->node.id == list) lnv_uidrag_follow_tab_(ui, n, hooks, &e->place);
    }
    if (d->landing != NULL && d->landing->node.id == list) lnv_uidrag_follow_tab_(ui, n, hooks, &d->landing->place);
    if (d->pressed_list.id == list && d->pressed_key != 0u) d->pressed_row = lnv_uidrag_tab_of_(ui, n, hooks, d->pressed_key);
    if (p == NULL || p->items.list.id != list) return;
    if (p->keys.count > 0u) now.first = lnv_uidrag_tab_of_(ui, n, hooks, *LNV_VEC_AT(&p->keys, uint64_t, 0u));
    was = p->items.ranges != NULL ? p->items.ranges[0].first : now.first;
    if (now.first != LNV_LIST_NO_INDEX) (void)lnv_uidrag_new_ranges_(ui->alloc, NULL, &now, 1u, &ranges);
    lnv_uidrag_set_ranges_(p, ranges);
    d->rows_lost = ranges == NULL;
    if (p->given && ranges != NULL && was != now.first) hooks->moved(ui, n->self_handle, was, now.first);
}

void lnv_uidrag_hook_nodes_(LnvUi *ui, LnvNode parent)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, parent);
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    if (hooks == NULL) return;
    if (hooks->bar != NULL) lnv_uidrag_tabs_changed_(ui, lnv_uidrag_get_(ui), n, hooks);
    else if (hooks->read != NULL) lnv_uidrag_tree_changed_(ui, lnv_uidrag_get_(ui), parent);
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
    return d->own != NULL && lnv_uidrag_range_of_(d->own, row) != UINT32_MAX;
}

/* ==== The picture ============================================================================ */

LnvVec2 lnv_uidrag_origin_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, uint32_t row)
{
    LnvRect r = hooks->rect(ui, n, row);
    LnvUiRows_ rows;
    lnv_uidrag_info_(ui, n, hooks, &rows);
    if (rows.tree != NULL && row < rows.count && n->layout_cache.direction != 2u) { /* it is only of what the delegate makes */
        r.x += LNV_W_TREE_LEAD_ + LNV_W_TREE_ARROW_ + (float)rows.nodes[row].depth * rows.indent;
    }
    return lnv_vec2(r.x, r.y);
}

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
    uint32_t serial = d->serial, changes, row, count = 0u;
    const LnvListRange *ranges;
    if (hooks == NULL) return;
    lnv_uidrag_unmake_parts_(ui, d);
    /* A list that is behind would be asked for a row that the model may not have any more: with the next update. */
    ranges = d->serial == serial ? lnv_uidrag_ranges_(d->own, &count) : NULL;
    if (count == 0u || lnv_uidrag_is_behind_(ui, list)) return;
    d->parts_made = true; /* also if it fails: there is a number to be seen then */
    row = d->pressed_row != LNV_LIST_NO_INDEX ? d->pressed_row : ranges[0].first;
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
    LnvStrBuf out;
    if (lnv_uidrag_get_(ui)->closing || lnv_ui_get_node_(ui, node) == NULL) return;
    lnv_strbuf_init(&out, ui->alloc);
    if (lnv_ui_append_builtin_str_(ui, text, a, b, &out) == LNV_OK && out.len <= LNV_UI_MAX_ANNOUNCE_BYTES) {
        (void)lnv_ui_semantic_announce(ui, lnv_semantic_id_node(node), LNV_LIVE_POLITE, lnv_strbuf_cstr(&out));
    }
    lnv_strbuf_destroy(&out);
}

uint32_t lnv_uidrag_new_row_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiDragPayload_ *p, const LnvDropPlace *place)
{
    uint32_t before = 0u, count, i;
    const LnvListRange *ranges = lnv_uidrag_ranges_(p, &count);
    if (p->tree == NULL) {
        for (i = 0u; i < count && ranges[i].first < place->index; ++i) {
            uint32_t left = place->index - ranges[i].first;
            before += left < ranges[i].count ? left : ranges[i].count;
        }
    } else {
        LnvUiRows_ rows;
        uint32_t parent, first, end, depth;
        lnv_uidrag_info_(ui, n, lnv_uidrag_rows_(ui, n), &rows);
        parent = lnv_uidrag_find_node_(&rows, place->parent);
        first = parent != LNV_LIST_NO_INDEX ? parent + 1u : 0u;
        depth = parent != LNV_LIST_NO_INDEX ? rows.nodes[parent].depth + 1u : 0u;
        end = parent != LNV_LIST_NO_INDEX ? lnv_uidrag_behind_(&rows, parent) : rows.count;
        for (i = 0u; i < count && ranges[i].first < end; ++i) { /* those that have the same parent, in front of that place */
            const LnvWtvRow_ *v = &rows.nodes[ranges[i].first];
            if (ranges[i].first >= first && v->depth == depth && v->pos_in_set <= place->index) before++;
        }
    }
    return place->index - before;
}

void lnv_uidrag_mot_dropped_(LnvUi *ui, LnvNode list, const LnvUiDragPayload_ *p, uint32_t row, uint32_t things)
{
    const LnvListRange *ranges = NULL;
    uint32_t rcnt = 0u;
    const uint64_t *ids = NULL;
    uint32_t icnt = 0u;
    LnvListRange rng;
    if (p != NULL && p->items.list.id == list.id) {
        if (p->tree != NULL) { ids = p->items.ids; icnt = p->items.count; }
        else ranges = lnv_uidrag_ranges_(p, &rcnt);
    }
    if (rcnt == 0u && icnt == 0u && things > 0u) {
        rng.first = row;
        rng.count = things;
        ranges = &rng;
        rcnt = 1u;
    }
    if (rcnt > 0u || icnt > 0u) ui->motion->hooks->rows_mark(ui, list, 2u, ranges, rcnt, ids, icnt);
}

void lnv_uidrag_moved_rows_(LnvUi *ui, LnvNode list, const LnvUiDragPayload_ *p, uint32_t row, bool last)
{
    const LnvUiNode_ *n;
    const LnvUiRowsHooks_ *hooks;
    uint32_t first = row, count, end;
    const LnvListRange *ranges;
    LnvUiRows_ rows;
    if (p->tree != NULL) lnv_uidrag_read_(ui, list, false);
    n = lnv_ui_get_node_(ui, list);
    hooks = lnv_uidrag_rows_(ui, n);
    if (hooks == NULL) return;
    lnv_uidrag_info_(ui, n, hooks, &rows);
    if (p->tree != NULL) {
        first = rows.ahead || p->items.count == 0u ? LNV_LIST_NO_INDEX : lnv_uidrag_find_node_(&rows, p->items.ids[0]);
        if (first == LNV_LIST_NO_INDEX) { /* in a node that is closed, or it has another name now */
            lnv_uidrag_say_(ui, list, LNV_UI_STR_DRAG_DROPPED, p->shown, 0u);
            return;
        }
        end = last ? lnv_uidrag_find_node_(&rows, p->items.ids[p->items.count - 1u]) : first;
        count = rows.nodes[first].pos_in_set;
        lnv_uidrag_say_(ui, list, LNV_UI_STR_DRAG_MOVED, count, rows.nodes[first].set_size);
        if (count == row + 1u || p->by_key) hooks->show(ui, list, end != LNV_LIST_NO_INDEX ? end : first);
        return;
    }
    ranges = lnv_uidrag_ranges_(p, &count);
    if (count > 0u && !rows.ahead) first = ranges[0].first; /* the application may know a better place */
    lnv_uidrag_say_(ui, list, LNV_UI_STR_DRAG_MOVED,
                    (hooks->bar != NULL ? lnv_w_tab_view_page_to_visual_(ui, n, first) : first) + 1u, rows.count);
    /* A list keeps what is in view where it is, so rows that come in front of its first one would be above it. But if the application
     * moves them later, there is nothing to be shown yet. */
    if (rows.ahead || (first != row && !p->by_key)) return;
    if (last && count > 0u) first = ranges[count - 1u].first + ranges[count - 1u].count - 1u;
    hooks->show(ui, list, first);
}

/* ==== Moving them without a pointer ========================================================== */

/* The place `steps` further for the nodes at `ranges` of a tree, among the children of the same parent, or (`level`) one level further
 * in or out. false: they stay. */
static bool lnv_uidrag_tree_step_(LnvUi *ui, const LnvUiRows_ *rows, const LnvListRange *ranges, uint32_t count, int32_t steps, bool level,
                                  LnvDropPlace *out)
{
    const LnvWtvRow_ *v = rows->nodes;
    const bool block = lnv_uidrag_is_block_(rows, ranges, count), down = steps > 0;
    const uint32_t from = down && !level ? ranges[count - 1u].first : ranges[0].first;
    uint32_t row = from;
    if (level) {
        if (!block) return false; /* there is not one place for all of them */
        row = down ? lnv_uidrag_sibling_(rows, from, false) : lnv_uidrag_parent_(rows, from);
        if (row == LNV_LIST_NO_INDEX) return false;
        if (!down) {
            lnv_uidrag_beside_(rows, row, true, out);
            return true;
        }
        out->where = LNV_DROP_BEFORE; /* the last child of the one in front of them */
        out->parent = v[row].node_id;
        if (row + 1u < from) {
            out->index = v[row + 1u].set_size;
        } else if (!v[row].expanded && v[row].has_children) {
            lnv_ui_begin_read_only_(ui);
            out->index = rows->tree->vtbl->child_count(rows->tree, out->parent);
            lnv_ui_end_read_only_(ui);
        }
        return true;
    }
    if (block) { /* else they come together first */
        for (; steps != 0; steps += down ? -1 : 1) {
            uint32_t next = lnv_uidrag_sibling_(rows, row, down);
            if (next == LNV_LIST_NO_INDEX) break;
            row = next;
        }
        if (row == from) return false;
    }
    lnv_uidrag_beside_(rows, row, down, out);
    return true;
}

/* The place `steps` further for the rows at `ranges`. false: they stay. */
static bool lnv_uidrag_step_to_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, const LnvUiRows_ *rows,
                                const LnvListRange *ranges, uint32_t count, int32_t steps, bool lines, LnvDropPlace *place)
{
    const LnvListRange *first = &ranges[0], *last = &ranges[count - 1u];
    uint32_t end = last->first + last->count, *out = &place->index;
    int64_t by = steps, to;
    memset(place, 0, sizeof(*place));
    place->where = LNV_DROP_BEFORE;
    if (steps == 0) return false;
    if (rows->tree != NULL) return lnv_uidrag_tree_step_(ui, rows, ranges, count, steps, lines, place);
    if (hooks->bar != NULL && count == 1u) {
        uint32_t row_vis = 0u, grp_lo = 0u, grp_hi = 0u;
        int64_t tv;
        lnv_uidrag_tab_group_(ui, n, first->first, &row_vis, &grp_lo, &grp_hi);
        if (grp_hi <= grp_lo + 1u) return false;
        tv = (int64_t)row_vis + by;
        if (tv < (int64_t)grp_lo) tv = (int64_t)grp_lo;
        if (tv >= (int64_t)grp_hi) tv = (int64_t)grp_hi - 1;
        if (tv == (int64_t)row_vis) return false;
        if (tv < (int64_t)row_vis) {
            *out = lnv_w_tab_view_visual_to_page_(ui, n, (uint32_t)tv);
        } else if ((uint32_t)tv + 1u < grp_hi) {
            *out = lnv_w_tab_view_visual_to_page_(ui, n, (uint32_t)tv + 1u);
        } else {
            *out = lnv_w_tab_view_visual_to_page_(ui, n, grp_hi - 1u) + 1u;
        }
        return true;
    }
    if (count > 1u) { /* first they come together */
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

/* onDragOver and onDrop for `d->own` at `place` of `list`, as if it had been dropped there. If that is refused, or cannot
 * be, `d->own` is still over the list. */
static LnvResult lnv_uidrag_drop_rows_(LnvUi *ui, LnvUiDrag_ *d, LnvNode list, const LnvDropPlace *place, LnvUiDropped_ *out_done)
{
    LnvResult r;
    uint32_t over;
    LnvUiDropAsk_ e, *asked;
    memset(&e, 0, sizeof(e));
    e.node = list;
    e.place = *place;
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
    if (r == LNV_OK && buf->count > 0u) lnv_uidrag_fill_(ui, n, hooks, buf, out);
    return r;
}

/* Whether a command can move rows of `list` now. Also a drag that is just leaving, or about to be dropped, has entries in `asks`. */
static LnvResult lnv_uidrag_can_move_(LnvUi *ui, const LnvUiDrag_ *d, LnvNode list)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, list);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (lnv_uidrag_rows_(ui, n) == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (d->closing || !lnv_uiev_can_reorder_(ui, n)) return LNV_ERR_PRECONDITION;
    return d->own != NULL || d->over || d->asks.count > 0u || d->landing != NULL || d->asking != 0u ? LNV_ERR_BUSY : LNV_OK;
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
    LnvDropPlace to;
    const LnvListRange *ranges;
    LnvVec buf;
    LnvResult r;
    uint32_t serial, count, changes = d->changes;
    uint64_t id = 0u;
    bool told;
    r = lnv_uidrag_can_move_(ui, d, list);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, list);
    hooks = lnv_uidrag_rows_(ui, n);
    lnv_uidrag_info_(ui, n, hooks, &rows);
    if (rows.tree != NULL) id = lnv_uidrag_key_(ui, n, &rows, row);
    lnv_uidrag_take_in_(ui, NULL);
    lnv_uidrag_read_(ui, list, true); /* a tree can be told of a change after others, and only looking shows it */
    told = lnv_uidrag_is_told_(ui, list);
    r = lnv_uidrag_can_move_(ui, d, list);
    if (r == LNV_OK && id != 0u) {
        n = lnv_ui_get_node_(ui, list);
        lnv_uidrag_info_(ui, n, hooks, &rows);
        row = lnv_uidrag_find_node_(&rows, id);
        told = told && row != LNV_LIST_NO_INDEX;
        changes = d->changes;
    }
    /* `row` can be another one now, and if the list is still behind, all of them. */
    if (r == LNV_OK && (!told || lnv_uidrag_is_behind_(ui, list) || (row != LNV_LIST_NO_INDEX && d->changes != changes))) r = LNV_ERR_BUSY;
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, list);
    lnv_vec_init(&buf, ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    lnv_ui_begin_read_only_(ui);
    r = lnv_uidrag_command_rows_(ui, n, row, &buf, &items);
    lnv_ui_end_read_only_(ui);
    memset(&rows, 0, sizeof(rows));
    hooks->info(ui, n, &rows);
    if (r == LNV_OK && items.count > 0u &&
        (items.ranges == NULL || lnv_uidrag_step_to_(ui, n, hooks, &rows, items.ranges, items.range_count, steps, lines, &to))) {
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
    ranges = lnv_uidrag_ranges_(p, &count);
    changes = d->changes; /* the model of a tree may be asked once more, and then `to` is no place any more */
    if (count > 0u && lnv_uidrag_step_to_(ui, n, hooks, &rows, ranges, count, steps, lines, &to) && d->changes == changes) {
        LnvUiDropped_ done;
        memset(&done, 0, sizeof(done));
        if (hooks->bar != NULL) to.key = lnv_uidrag_page_(ui, lnv_ui_get_node_(ui, list), to.index);
        r = lnv_uidrag_drop_rows_(ui, d, list, &to, &done);
        if (done.action != LNV_DRAG_ACTION_NONE && lines && steps > 0 && p->tree != NULL && lnv_uidrag_tree_of_(ui, list) == p->tree) {
            hooks->open(ui, list, to.parent); /* or they are not to be seen */
        }
        if (done.action != LNV_DRAG_ACTION_NONE) lnv_uidrag_moved_rows_(ui, list, p, done.row, steps > 0);
    }
    if (d->content == p) lnv_uidrag_leave_(ui, d); /* it has been refused, or could not be: the list hears that */
    if (d->serial == serial) lnv_uidrag_tell_source_(ui, d);
    ui->callback_depth--;
    lnv_uidrag_payload_release_(p);
    return r != LNV_OK || lnv_ui_get_node_(ui, list) != NULL ? r : LNV_ERR_STALE_HANDLE;
}

bool lnv_uidrag_hook_key_(LnvUi *ui, const LnvUiNode_ *n, LnvKey key)
{
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
    const bool upright = key == LNV_KEY_UP || key == LNV_KEY_DOWN, mirrored = n->layout_cache.direction == 2u;
    bool forward = key == LNV_KEY_DOWN || key == LNV_KEY_RIGHT, lines;
    LnvUiRows_ rows;
    if (hooks == NULL) return false;
    lnv_uidrag_info_(ui, n, hooks, &rows);
    lines = upright != rows.horizontal; /* to the next row, or line of a grid; in a tree the others go to another level */
    if (rows.tree != NULL) {
        lines = !upright;
        if (lines && mirrored) forward = !forward;
    } else if (hooks->bar != NULL) {
        if (!lines) return false;
        if (rows.horizontal && mirrored) forward = !forward;
    } else {
        if (!lines && !rows.horizontal && !rows.grid) return false;
        if (!lines && !rows.horizontal && mirrored) forward = !forward;
    }
    (void)lnv_uidrag_hook_move_(ui, n->self_handle, LNV_LIST_NO_INDEX, forward ? 1 : -1, lines);
    return true;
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
