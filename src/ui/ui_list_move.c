/*
 * Lunivect UI - moving rows of an array the way a drop asks for (RFC-0040 §5.1).
 * SPDX-License-Identifier: MIT
 *
 * A file of its own: a program that does not call it does not contain it.
 */
#include "lunivect/core/alloc.h"
#include "lunivect/ui_drag.h"

#include <string.h>

#define LNV_UILM_MAX_RANGES_ 16u

typedef struct LnvUiListStep_ {
    uint32_t from;
    uint32_t count;
    uint32_t to;                 /* counted without the block, as in LnvListChange */
} LnvUiListStep_;

/* The rows of `r` in front of `split`, or those from it on; count 0: none. */
static LnvListRange lnv_uilm_part_(const LnvListRange *r, uint32_t split, bool front)
{
    uint32_t end = r->first + r->count;
    LnvListRange part;
    if (front) {
        part.first = r->first;
        part.count = r->first >= split ? 0u : (end < split ? end : split) - r->first;
    } else {
        part.first = r->first > split ? r->first : split;
        part.count = end > part.first ? end - part.first : 0u;
    }
    return part;
}

static size_t lnv_uilm_buffer_rows_(const LnvUiListStep_ *s)
{
    uint32_t way = s->from < s->to ? s->to - s->from : s->from - s->to;
    return way < s->count ? way : s->count;
}

/* Two neighbours change places: the block and what is on its way. `tmp` has room for the smaller one. */
static void lnv_uilm_step_(uint8_t *list, size_t size, const LnvUiListStep_ *s, uint8_t *tmp)
{
    bool down = s->from < s->to;
    uint8_t *at = list + (size_t)(down ? s->from : s->to) * size;
    size_t left = (size_t)(down ? s->count : s->from - s->to) * size;
    size_t right = (size_t)(down ? s->to - s->from : s->count) * size;
    if (left <= right) {
        memcpy(tmp, at, left);
        memmove(at, at + left, right);
        memcpy(at + right, tmp, left);
    } else {
        memcpy(tmp, at + left, right);
        memmove(at + right, at, left);
        memcpy(at, tmp, right);
    }
}

/* All ranges at once. `tmp` has room for the `total` rows in them, `front` of which are in front of `to`. */
static void lnv_uilm_rebuild_(uint8_t *list, size_t size, const LnvListRange *ranges, uint32_t range_count, uint32_t to,
                              uint32_t front, uint32_t total, uint8_t *tmp)
{
    uint8_t *out = tmp;
    uint32_t i, at;
    for (i = 0u; i < range_count; ++i) {
        size_t n = (size_t)ranges[i].count * size;
        memcpy(out, list + (size_t)ranges[i].first * size, n);
        out += n;
    }
    /* The others close the gaps, away from `to`. */
    for (i = 0u, at = ranges[0].first; i < range_count && ranges[i].first < to; ++i) {
        uint32_t from = ranges[i].first + ranges[i].count, end = i + 1u < range_count ? ranges[i + 1u].first : to;
        if (end > to) end = to;
        if (from >= end) continue;
        memmove(list + (size_t)at * size, list + (size_t)from * size, (size_t)(end - from) * size);
        at += end - from;
    }
    at = ranges[range_count - 1u].first + ranges[range_count - 1u].count;
    for (i = range_count; i > 0u && ranges[i - 1u].first + ranges[i - 1u].count > to; --i) {
        uint32_t end = ranges[i - 1u].first, from = i > 1u ? ranges[i - 2u].first + ranges[i - 2u].count : to;
        if (from < to) from = to;
        if (from >= end) continue;
        at -= end - from;
        memmove(list + (size_t)at * size, list + (size_t)from * size, (size_t)(end - from) * size);
    }
    memcpy(list + (size_t)(to - front) * size, tmp, (size_t)total * size);
}

LnvResult lnv_list_move_items(void *items, size_t item_size, uint32_t count, const LnvListRange *ranges, uint32_t range_count,
                              uint32_t to_index, LnvListModelChangedFn changed, void *changed_user, const LnvAllocator *allocator)
{
    LnvUiListStep_ steps[LNV_UILM_MAX_RANGES_ + 1u]; /* one range can be on both sides */
    uint8_t on_stack[512];
    uint8_t *tmp = on_stack;
    size_t bytes, rows = 0u;
    uint32_t i, k, at = 0u, front = 0u, total = 0u, step_count = 0u;
    bool moves = false;
    LnvListChange change;

    LNV_VERIFY_ARG(item_size > 0u && (items != NULL || count == 0u) && (ranges != NULL || range_count == 0u) && to_index <= count);
    if (lnv_mul_overflow_size(count, item_size, &bytes)) return LNV_ERR_OVERFLOW;
    for (i = 0u; i < range_count; ++i) {
        LNV_VERIFY_ARG(ranges[i].first >= at && ranges[i].first <= count && ranges[i].count <= count - ranges[i].first);
        at = ranges[i].first + ranges[i].count;
        total += ranges[i].count;
    }

    /* The rows in front of `to_index` first, the nearest one first: then no step changes where the next one begins. */
    for (k = 0u; k < 2u; ++k) {
        uint32_t gathered = 0u;
        for (i = 0u; i < range_count; ++i) {
            LnvListRange part = lnv_uilm_part_(&ranges[k == 0u ? range_count - 1u - i : i], to_index, k == 0u);
            LnvUiListStep_ s;
            if (part.count == 0u) continue;
            s.from = part.first;
            s.count = part.count;
            s.to = k == 0u ? to_index - gathered - part.count : to_index + gathered;
            gathered += part.count;
            if (s.from == s.to) continue;
            moves = true;
            if (range_count > LNV_UILM_MAX_RANGES_) continue;
            if (lnv_uilm_buffer_rows_(&s) > rows) rows = lnv_uilm_buffer_rows_(&s);
            steps[step_count++] = s;
        }
        if (k == 0u) front = gathered;
    }
    if (!moves) return LNV_OK;

    if (range_count > LNV_UILM_MAX_RANGES_) rows = total;
    bytes = rows * item_size; /* less than the array */
    if (allocator == NULL) allocator = lnv_default_allocator();
    if (bytes > sizeof(on_stack)) {
        tmp = (uint8_t *)lnv_alloc(allocator, bytes, 1u);
        if (tmp == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }
    /* From here on `ranges` is not read again once `changed` has been called: a list may keep its own ranges up to date. */
    memset(&change, 0, sizeof(change));
    if (range_count > LNV_UILM_MAX_RANGES_) {
        lnv_uilm_rebuild_((uint8_t *)items, item_size, ranges, range_count, to_index, front, total, tmp);
        change.kind = LNV_LIST_CHANGE_RESET;
        if (changed != NULL) changed(changed_user, &change);
    }
    change.kind = LNV_LIST_CHANGE_MOVE;
    for (i = 0u; i < step_count; ++i) {
        lnv_uilm_step_((uint8_t *)items, item_size, &steps[i], tmp);
        change.index = steps[i].from;
        change.count = steps[i].count;
        change.to_index = steps[i].to;
        if (changed != NULL) changed(changed_user, &change);
    }
    if (tmp != on_stack) lnv_free(allocator, tmp, bytes, 1u);
    return LNV_OK;
}
