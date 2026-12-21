/*
 * Lunivect Core - document-level undo/redo stack (RFC-0028 §6).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/undo.h"
#include "lunivect/core/overflow.h"

#include <string.h>

#define UNDO_MIN_MAX_BYTES_ 4096u

typedef struct LnvUndoCmd_ {
    const LnvUndoCommandVtbl *vtbl;
    void *user;
    uint64_t merge_id;
    size_t memory_bytes;
} LnvUndoCmd_;

typedef struct LnvUndoEntry_ {
    LnvUndoCmd_ *cmds;
    uint32_t cmd_count;
    uint32_t cmd_cap;
    size_t total_bytes;
    bool is_group;
    char label[LNV_UNDO_MAX_LABEL_BYTES + 1u];
} LnvUndoEntry_;

typedef struct LnvUndoGroupFrame_ {
    uint32_t start_cmd_index;
    char label[LNV_UNDO_MAX_LABEL_BYTES + 1u];
} LnvUndoGroupFrame_;

struct LnvUndoStack {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    size_t max_bytes;
    uint32_t max_entries;

    LnvUndoEntry_ *entries;
    uint32_t count;
    uint32_t cap;
    uint32_t index;
    int64_t clean_index; /* -1 when invalidated by truncation/eviction/disaster recovery */
    size_t committed_bytes;

    LnvUndoCmd_ *pending_cmds;
    uint32_t pending_count;
    uint32_t pending_cap;
    size_t pending_bytes;

    LnvUndoGroupFrame_ groups[LNV_UNDO_MAX_GROUP_DEPTH];
    uint32_t group_depth;

    bool sealed;
    bool in_callback;

    LnvUndoListenerFn listener;
    void *listener_user;
};

static LnvResult undo_validate_label_(const char *label_utf8, char out_buf[LNV_UNDO_MAX_LABEL_BYTES + 1u])
{
    size_t len = 0u;
    if (label_utf8 == NULL) {
        out_buf[0] = '\0';
        return LNV_OK;
    }
    while (len <= LNV_UNDO_MAX_LABEL_BYTES && label_utf8[len] != '\0') {
        ++len;
    }
    if (len > LNV_UNDO_MAX_LABEL_BYTES) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (len > 0u) {
        memcpy(out_buf, label_utf8, len);
    }
    out_buf[len] = '\0';
    return LNV_OK;
}

static void undo_destroy_cmd_(LnvUndoStack *stack, LnvUndoCmd_ *cmd)
{
    bool prev_cb;
    if (cmd->vtbl != NULL && cmd->vtbl->destroy != NULL) {
        prev_cb = stack->in_callback;
        stack->in_callback = true;
        cmd->vtbl->destroy(cmd->user, stack->alloc);
        stack->in_callback = prev_cb;
    }
    cmd->vtbl = NULL;
    cmd->user = NULL;
    cmd->merge_id = 0u;
    cmd->memory_bytes = 0u;
}

static void undo_destroy_entry_(LnvUndoStack *stack, LnvUndoEntry_ *entry)
{
    uint32_t i = entry->cmd_count;
    while (i > 0u) {
        --i;
        undo_destroy_cmd_(stack, &entry->cmds[i]);
    }
    if (entry->cmds != NULL) {
        lnv_free(stack->alloc, entry->cmds, (size_t)entry->cmd_cap * sizeof(LnvUndoCmd_),
                 LNV_ALIGNOF(LnvUndoCmd_));
    }
    entry->cmds = NULL;
    entry->cmd_count = 0u;
    entry->cmd_cap = 0u;
    entry->total_bytes = 0u;
    entry->is_group = false;
    entry->label[0] = '\0';
}

static size_t undo_total_bytes_(const LnvUndoStack *stack)
{
    size_t total = 0u;
    if (lnv_add_overflow_size(stack->committed_bytes, stack->pending_bytes, &total)) {
        return SIZE_MAX;
    }
    return total;
}

static void undo_fill_snapshot_(const LnvUndoStack *stack, LnvUndoStateSnapshot *out)
{
    memset(out, 0, sizeof(*out));
    out->size = (uint32_t)sizeof(*out);
    out->count = stack->count;
    out->index = stack->index;
    out->used_bytes = undo_total_bytes_(stack);
    out->can_undo = (stack->group_depth == 0u && stack->index > 0u);
    out->can_redo = (stack->group_depth == 0u && stack->index < stack->count);
    out->is_clean = (stack->group_depth == 0u && stack->clean_index >= 0 &&
                     (uint64_t)stack->clean_index == (uint64_t)stack->index);
    out->undo_label = out->can_undo ? stack->entries[stack->index - 1u].label : NULL;
    out->redo_label = out->can_redo ? stack->entries[stack->index].label : NULL;
}

static void undo_notify_(LnvUndoStack *stack)
{
    LnvUndoStateSnapshot snap;
    bool prev_cb;
    if (stack->listener == NULL) return;
    undo_fill_snapshot_(stack, &snap);
    prev_cb = stack->in_callback;
    stack->in_callback = true;
    stack->listener(stack, &snap, stack->listener_user);
    stack->in_callback = prev_cb;
}

static void undo_clear_all_internal_(LnvUndoStack *stack, bool set_clean_zero)
{
    uint32_t i;
    i = stack->pending_count;
    while (i > 0u) {
        --i;
        undo_destroy_cmd_(stack, &stack->pending_cmds[i]);
    }
    stack->pending_count = 0u;
    stack->pending_bytes = 0u;
    stack->group_depth = 0u;

    i = stack->count;
    while (i > 0u) {
        --i;
        undo_destroy_entry_(stack, &stack->entries[i]);
    }
    stack->count = 0u;
    stack->index = 0u;
    stack->committed_bytes = 0u;
    stack->clean_index = set_clean_zero ? 0 : -1;
    stack->sealed = true;
}

static void undo_truncate_redo_(LnvUndoStack *stack)
{
    if (stack->index >= stack->count) return;
    while (stack->count > stack->index) {
        uint32_t slot = stack->count - 1u;
        size_t bytes = stack->entries[slot].total_bytes;
        undo_destroy_entry_(stack, &stack->entries[slot]);
        stack->count = slot;
        stack->committed_bytes = (stack->committed_bytes >= bytes)
                                     ? (stack->committed_bytes - bytes)
                                     : 0u;
    }
    if (stack->clean_index > (int64_t)stack->index) {
        stack->clean_index = -1;
    }
}

static void undo_evict_oldest_(LnvUndoStack *stack, uint32_t keep_tail_count)
{
    uint32_t reserve_pending = (stack->group_depth > 0u) ? 1u : 0u;
    while (stack->count > keep_tail_count) {
        bool over_entries = (stack->count + reserve_pending > stack->max_entries);
        bool over_bytes = (undo_total_bytes_(stack) > stack->max_bytes);
        size_t victim_bytes;
        if (!over_entries && !over_bytes) break;

        victim_bytes = stack->entries[0].total_bytes;
        undo_destroy_entry_(stack, &stack->entries[0]);
        if (stack->count > 1u) {
            memmove(&stack->entries[0], &stack->entries[1],
                    (size_t)(stack->count - 1u) * sizeof(LnvUndoEntry_));
        }
        stack->count -= 1u;
        if (stack->index > 0u) {
            stack->index -= 1u;
        }
        stack->committed_bytes = (stack->committed_bytes >= victim_bytes)
                                     ? (stack->committed_bytes - victim_bytes)
                                     : 0u;
        if (stack->clean_index == 0) {
            stack->clean_index = -1;
        } else if (stack->clean_index > 0) {
            stack->clean_index -= 1;
        }
    }
}

static LnvResult undo_reserve_entries_(LnvUndoStack *stack, uint32_t needed)
{
    uint32_t new_cap;
    size_t old_bytes = 0u, new_bytes = 0u;
    LnvUndoEntry_ *grown;
    if (needed <= stack->cap) return LNV_OK;
    new_cap = (stack->cap == 0u) ? 8u : stack->cap;
    while (new_cap < needed) {
        if (new_cap > UINT32_MAX / 2u) {
            new_cap = needed;
            break;
        }
        new_cap *= 2u;
    }
    if (lnv_mul_overflow_size((size_t)stack->cap, sizeof(LnvUndoEntry_), &old_bytes) ||
        lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvUndoEntry_), &new_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    grown = (LnvUndoEntry_ *)lnv_realloc(stack->alloc, stack->entries, old_bytes, new_bytes,
                                         LNV_ALIGNOF(LnvUndoEntry_));
    if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
    stack->entries = grown;
    stack->cap = new_cap;
    return LNV_OK;
}

static LnvResult undo_reserve_pending_cmds_(LnvUndoStack *stack, uint32_t needed)
{
    uint32_t new_cap;
    size_t old_bytes = 0u, new_bytes = 0u;
    LnvUndoCmd_ *grown;
    if (needed <= stack->pending_cap) return LNV_OK;
    new_cap = (stack->pending_cap == 0u) ? 8u : stack->pending_cap;
    while (new_cap < needed) {
        if (new_cap > UINT32_MAX / 2u) {
            new_cap = needed;
            break;
        }
        new_cap *= 2u;
    }
    if (lnv_mul_overflow_size((size_t)stack->pending_cap, sizeof(LnvUndoCmd_), &old_bytes) ||
        lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvUndoCmd_), &new_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    grown = (LnvUndoCmd_ *)lnv_realloc(stack->alloc, stack->pending_cmds, old_bytes, new_bytes,
                                       LNV_ALIGNOF(LnvUndoCmd_));
    if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
    stack->pending_cmds = grown;
    stack->pending_cap = new_cap;
    return LNV_OK;
}

static bool undo_can_merge_with_(const LnvUndoStack *stack, const LnvUndoCmd_ *existing,
                                 const LnvUndoCommandDesc *desc)
{
    if (stack->sealed) return false;
    if (desc->merge_id == 0u) return false;
    if (existing->merge_id != desc->merge_id) return false;
    if (existing->vtbl != desc->vtbl) return false;
    if (desc->vtbl->try_merge == NULL) return false;
    return true;
}

/* ==== Public API ========================================================================= */

LnvResult lnv_undo_stack_create(LnvContext *ctx, const LnvUndoStackDesc *desc,
                                LnvUndoStack **out_stack)
{
    LnvResult r;
    size_t max_bytes = LNV_UNDO_DEFAULT_MAX_BYTES;
    uint32_t max_entries = LNV_UNDO_DEFAULT_MAX_ENTRIES;
    const LnvAllocator *alloc;
    LnvUndoStack *stack;

    if (out_stack != NULL) *out_stack = NULL;
    if (ctx == NULL || out_stack == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ctx);
    if (r != LNV_OK) return r;

    if (desc != NULL) {
        if (desc->size < (uint32_t)LNV_SIZE_THROUGH(LnvUndoStackDesc, max_entries)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (desc->max_bytes != 0u) {
            if (desc->max_bytes < UNDO_MIN_MAX_BYTES_) {
                return LNV_ERR_INVALID_ARGUMENT;
            }
            max_bytes = desc->max_bytes;
        }
        if (desc->max_entries != 0u) {
            max_entries = desc->max_entries;
        }
    }

    alloc = lnv_context_allocator(ctx);
    stack = (LnvUndoStack *)lnv_alloc(alloc, sizeof(LnvUndoStack), LNV_ALIGNOF(LnvUndoStack));
    if (stack == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(stack, 0, sizeof(*stack));
    stack->ctx = ctx;
    stack->alloc = alloc;
    stack->max_bytes = max_bytes;
    stack->max_entries = max_entries;
    stack->clean_index = 0;
    stack->sealed = true;

    lnv_context_object_created(ctx);
    *out_stack = stack;
    return LNV_OK;
}

void lnv_undo_stack_destroy(LnvUndoStack *stack)
{
    LnvContext *ctx;
    const LnvAllocator *alloc;
    if (stack == NULL) return;
    LNV_ASSERT(!stack->in_callback);
    if (stack->in_callback) return;
    if (lnv_context_check_thread(stack->ctx) != LNV_OK) {
        LNV_ASSERT(false);
        return;
    }

    undo_clear_all_internal_(stack, true);
    if (stack->entries != NULL) {
        lnv_free(stack->alloc, stack->entries, (size_t)stack->cap * sizeof(LnvUndoEntry_),
                 LNV_ALIGNOF(LnvUndoEntry_));
        stack->entries = NULL;
        stack->cap = 0u;
    }
    if (stack->pending_cmds != NULL) {
        lnv_free(stack->alloc, stack->pending_cmds,
                 (size_t)stack->pending_cap * sizeof(LnvUndoCmd_),
                 LNV_ALIGNOF(LnvUndoCmd_));
        stack->pending_cmds = NULL;
        stack->pending_cap = 0u;
    }

    ctx = stack->ctx;
    alloc = stack->alloc;
    lnv_free(alloc, stack, sizeof(LnvUndoStack), LNV_ALIGNOF(LnvUndoStack));
    lnv_context_object_destroyed(ctx);
}

LnvResult lnv_undo_stack_push(LnvUndoStack *stack, const LnvUndoCommandDesc *desc)
{
    LnvResult r;
    char label[LNV_UNDO_MAX_LABEL_BYTES + 1u];
    LnvUndoCmd_ *single_buf = NULL;
    LnvUndoCmd_ *merge_target = NULL;
    bool will_merge = false;
    bool prev_cb;

    if (stack == NULL || desc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(stack->ctx);
    if (r != LNV_OK) return r;
    if (stack->in_callback) return LNV_ERR_PRECONDITION;

    if (desc->size < (uint32_t)LNV_SIZE_THROUGH(LnvUndoCommandDesc, flags) ||
        desc->vtbl == NULL ||
        desc->vtbl->size < (uint32_t)LNV_SIZE_THROUGH(LnvUndoCommandVtbl, destroy) ||
        desc->vtbl->redo == NULL ||
        desc->vtbl->undo == NULL ||
        (desc->flags & ~(LNV_UNDO_PUSH_ALREADY_APPLIED)) != 0u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    r = undo_validate_label_(desc->label_utf8, label);
    if (r != LNV_OK) return r;

    if (desc->memory_bytes > stack->max_bytes) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    /* Check group memory bound and reserve all storage BEFORE invoking redo(),
     * so any limit error or OOM leaves the stack untouched and cmd_user with the caller. */
    if (stack->group_depth > 0u) {
        size_t next_pending_bytes = 0u;
        uint32_t frame_start = stack->groups[stack->group_depth - 1u].start_cmd_index;
        if (stack->pending_count > frame_start) {
            LnvUndoCmd_ *top = &stack->pending_cmds[stack->pending_count - 1u];
            if (undo_can_merge_with_(stack, top, desc)) {
                will_merge = true;
                merge_target = top;
            }
        }
        if (!will_merge) {
            if (lnv_add_overflow_size(stack->pending_bytes, desc->memory_bytes,
                                      &next_pending_bytes) ||
                next_pending_bytes > stack->max_bytes) {
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            if (stack->pending_count == UINT32_MAX) {
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            r = undo_reserve_pending_cmds_(stack, stack->pending_count + 1u);
            if (r != LNV_OK) return r;
        }
    } else {
        if (stack->index > 0u &&
            !stack->entries[stack->index - 1u].is_group &&
            stack->clean_index != (int64_t)stack->index) {
            LnvUndoCmd_ *top = &stack->entries[stack->index - 1u].cmds[0];
            if (undo_can_merge_with_(stack, top, desc)) {
                will_merge = true;
                merge_target = top;
            }
        }
        if (!will_merge) {
            if (stack->index == UINT32_MAX) {
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            r = undo_reserve_entries_(stack, stack->index + 1u);
            if (r != LNV_OK) return r;
            single_buf = (LnvUndoCmd_ *)lnv_alloc(stack->alloc, sizeof(LnvUndoCmd_),
                                                  LNV_ALIGNOF(LnvUndoCmd_));
            if (single_buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
        }
    }

    /* Reserve storage for merge-decline fallback too? Only move truncate AFTER merge/reserve succeeds. */
    if ((desc->flags & LNV_UNDO_PUSH_ALREADY_APPLIED) == 0u) {
        prev_cb = stack->in_callback;
        stack->in_callback = true;
        r = desc->vtbl->redo(desc->cmd_user);
        stack->in_callback = prev_cb;
        if (r != LNV_OK) {
            if (single_buf != NULL) {
                lnv_free(stack->alloc, single_buf, sizeof(LnvUndoCmd_), LNV_ALIGNOF(LnvUndoCmd_));
            }
            return r;
        }
    }

    if (will_merge && merge_target != NULL) {
        size_t old_bytes = merge_target->memory_bytes;
        size_t new_bytes = old_bytes;
        bool merged;
        prev_cb = stack->in_callback;
        stack->in_callback = true;
        merged = merge_target->vtbl->try_merge(merge_target->user, desc->cmd_user, &new_bytes);
        stack->in_callback = prev_cb;
        if (merged) {
            LnvUndoCmd_ incoming;
            undo_truncate_redo_(stack);
            incoming.vtbl = desc->vtbl;
            incoming.user = desc->cmd_user;
            incoming.merge_id = desc->merge_id;
            incoming.memory_bytes = desc->memory_bytes;
            undo_destroy_cmd_(stack, &incoming);
            merge_target->memory_bytes = new_bytes;
            if (stack->group_depth > 0u) {
                stack->pending_bytes = (stack->pending_bytes >= old_bytes)
                                           ? (stack->pending_bytes - old_bytes)
                                           : 0u;
                if (lnv_add_overflow_size(stack->pending_bytes, new_bytes,
                                          &stack->pending_bytes)) {
                    stack->pending_bytes = SIZE_MAX;
                }
                undo_evict_oldest_(stack, 0u);
            } else {
                LnvUndoEntry_ *top_entry = &stack->entries[stack->index - 1u];
                top_entry->total_bytes = new_bytes;
                stack->committed_bytes = (stack->committed_bytes >= old_bytes)
                                             ? (stack->committed_bytes - old_bytes)
                                             : 0u;
                if (lnv_add_overflow_size(stack->committed_bytes, new_bytes,
                                          &stack->committed_bytes)) {
                    stack->committed_bytes = SIZE_MAX;
                }
                undo_evict_oldest_(stack, 1u);
            }
            if (single_buf != NULL) {
                lnv_free(stack->alloc, single_buf, sizeof(LnvUndoCmd_), LNV_ALIGNOF(LnvUndoCmd_));
            }
            stack->sealed = false;
            undo_notify_(stack);
            return LNV_OK;
        }
        /* try_merge declined: ensure fallback storage before truncating redo branch. */
        if (stack->group_depth > 0u) {
            size_t next_pending_bytes = 0u;
            bool over = lnv_add_overflow_size(stack->pending_bytes, desc->memory_bytes,
                                              &next_pending_bytes) ||
                        next_pending_bytes > stack->max_bytes ||
                        stack->pending_count == UINT32_MAX;
            if (over || undo_reserve_pending_cmds_(stack, stack->pending_count + 1u) != LNV_OK) {
                if ((desc->flags & LNV_UNDO_PUSH_ALREADY_APPLIED) == 0u) {
                    LnvResult ur;
                    prev_cb = stack->in_callback;
                    stack->in_callback = true;
                    ur = desc->vtbl->undo(desc->cmd_user);
                    stack->in_callback = prev_cb;
                    (void)ur;
                }
                return over ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
            }
        } else {
            bool over = (stack->index == UINT32_MAX);
            if (over || undo_reserve_entries_(stack, stack->index + 1u) != LNV_OK) {
                if ((desc->flags & LNV_UNDO_PUSH_ALREADY_APPLIED) == 0u) {
                    LnvResult ur;
                    prev_cb = stack->in_callback;
                    stack->in_callback = true;
                    ur = desc->vtbl->undo(desc->cmd_user);
                    stack->in_callback = prev_cb;
                    (void)ur;
                }
                return over ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
            }
            single_buf = (LnvUndoCmd_ *)lnv_alloc(stack->alloc, sizeof(LnvUndoCmd_),
                                                  LNV_ALIGNOF(LnvUndoCmd_));
            if (single_buf == NULL) {
                if ((desc->flags & LNV_UNDO_PUSH_ALREADY_APPLIED) == 0u) {
                    LnvResult ur;
                    prev_cb = stack->in_callback;
                    stack->in_callback = true;
                    ur = desc->vtbl->undo(desc->cmd_user);
                    stack->in_callback = prev_cb;
                    (void)ur;
                }
                return LNV_ERR_OUT_OF_MEMORY;
            }
        }
    }

    /* Ownership transfers below this point: no fallible paths remain. */
    undo_truncate_redo_(stack);

    if (stack->group_depth > 0u) {
        LnvUndoCmd_ *slot = &stack->pending_cmds[stack->pending_count++];
        slot->vtbl = desc->vtbl;
        slot->user = desc->cmd_user;
        slot->merge_id = desc->merge_id;
        slot->memory_bytes = desc->memory_bytes;
        stack->pending_bytes += desc->memory_bytes;
        undo_evict_oldest_(stack, 0u);
    } else {
        LnvUndoEntry_ *entry = &stack->entries[stack->count];
        single_buf[0].vtbl = desc->vtbl;
        single_buf[0].user = desc->cmd_user;
        single_buf[0].merge_id = desc->merge_id;
        single_buf[0].memory_bytes = desc->memory_bytes;
        entry->cmds = single_buf;
        entry->cmd_count = 1u;
        entry->cmd_cap = 1u;
        entry->total_bytes = desc->memory_bytes;
        entry->is_group = false;
        memcpy(entry->label, label, sizeof(label));
        stack->count += 1u;
        stack->index = stack->count;
        stack->committed_bytes += desc->memory_bytes;
        undo_evict_oldest_(stack, 1u);
    }

    stack->sealed = false;
    undo_notify_(stack);
    return LNV_OK;
}

LnvResult lnv_undo_stack_undo(LnvUndoStack *stack)
{
    LnvResult r;
    LnvUndoEntry_ *entry;
    uint32_t i;
    bool prev_cb;

    if (stack == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(stack->ctx);
    if (r != LNV_OK) return r;
    if (stack->in_callback || stack->group_depth > 0u) return LNV_ERR_PRECONDITION;
    if (stack->index == 0u) return LNV_OK;

    entry = &stack->entries[stack->index - 1u];
    prev_cb = stack->in_callback;
    stack->in_callback = true;
    for (i = entry->cmd_count; i > 0u; --i) {
        uint32_t k = i - 1u;
        r = entry->cmds[k].vtbl->undo(entry->cmds[k].user);
        if (r != LNV_OK) {
            uint32_t j;
            bool rollback_ok = true;
            for (j = k + 1u; j < entry->cmd_count; ++j) {
                if (entry->cmds[j].vtbl->redo(entry->cmds[j].user) != LNV_OK) {
                    rollback_ok = false;
                    break;
                }
            }
            stack->in_callback = prev_cb;
            if (!rollback_ok) {
                undo_clear_all_internal_(stack, false);
                undo_notify_(stack);
            } else {
                stack->sealed = true;
            }
            return r;
        }
    }
    stack->in_callback = prev_cb;

    stack->index -= 1u;
    stack->sealed = true;
    undo_notify_(stack);
    return LNV_OK;
}

LnvResult lnv_undo_stack_redo(LnvUndoStack *stack)
{
    LnvResult r;
    LnvUndoEntry_ *entry;
    uint32_t i;
    bool prev_cb;

    if (stack == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(stack->ctx);
    if (r != LNV_OK) return r;
    if (stack->in_callback || stack->group_depth > 0u) return LNV_ERR_PRECONDITION;
    if (stack->index >= stack->count) return LNV_OK;

    entry = &stack->entries[stack->index];
    prev_cb = stack->in_callback;
    stack->in_callback = true;
    for (i = 0u; i < entry->cmd_count; ++i) {
        r = entry->cmds[i].vtbl->redo(entry->cmds[i].user);
        if (r != LNV_OK) {
            uint32_t j = i;
            bool rollback_ok = true;
            while (j > 0u) {
                --j;
                if (entry->cmds[j].vtbl->undo(entry->cmds[j].user) != LNV_OK) {
                    rollback_ok = false;
                    break;
                }
            }
            stack->in_callback = prev_cb;
            if (!rollback_ok) {
                undo_clear_all_internal_(stack, false);
                undo_notify_(stack);
            } else {
                stack->sealed = true;
            }
            return r;
        }
    }
    stack->in_callback = prev_cb;

    stack->index += 1u;
    stack->sealed = true;
    undo_notify_(stack);
    return LNV_OK;
}

LnvResult lnv_undo_stack_begin_group(LnvUndoStack *stack, const char *label_utf8)
{
    LnvResult r;
    char label[LNV_UNDO_MAX_LABEL_BYTES + 1u];
    LnvUndoGroupFrame_ *frame;

    if (stack == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(stack->ctx);
    if (r != LNV_OK) return r;
    if (stack->in_callback) return LNV_ERR_PRECONDITION;
    if (stack->group_depth >= LNV_UNDO_MAX_GROUP_DEPTH) return LNV_ERR_LIMIT_EXCEEDED;

    r = undo_validate_label_(label_utf8, label);
    if (r != LNV_OK) return r;

    frame = &stack->groups[stack->group_depth++];
    frame->start_cmd_index = stack->pending_count;
    memcpy(frame->label, label, sizeof(label));
    stack->sealed = true;
    return LNV_OK;
}

LnvResult lnv_undo_stack_end_group(LnvUndoStack *stack)
{
    LnvResult r;
    LnvUndoGroupFrame_ frame;
    LnvUndoCmd_ *buf;
    LnvUndoEntry_ *entry;
    size_t buf_bytes = 0u;

    if (stack == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(stack->ctx);
    if (r != LNV_OK) return r;
    if (stack->in_callback || stack->group_depth == 0u) return LNV_ERR_PRECONDITION;

    frame = stack->groups[stack->group_depth - 1u];
    if (stack->group_depth > 1u) {
        stack->group_depth -= 1u;
        stack->sealed = true;
        return LNV_OK;
    }

    if (stack->pending_count == frame.start_cmd_index) {
        stack->group_depth = 0u;
        stack->sealed = true;
        return LNV_OK;
    }

    /* Outer group commit: allocate entry storage before mutating group_depth. */
    if (stack->index == UINT32_MAX) return LNV_ERR_LIMIT_EXCEEDED;
    r = undo_reserve_entries_(stack, stack->index + 1u);
    if (r != LNV_OK) return r;
    if (lnv_mul_overflow_size((size_t)stack->pending_count, sizeof(LnvUndoCmd_), &buf_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    buf = (LnvUndoCmd_ *)lnv_alloc(stack->alloc, buf_bytes, LNV_ALIGNOF(LnvUndoCmd_));
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;

    undo_truncate_redo_(stack);
    memcpy(buf, stack->pending_cmds, buf_bytes);

    entry = &stack->entries[stack->count];
    entry->cmds = buf;
    entry->cmd_count = stack->pending_count;
    entry->cmd_cap = stack->pending_count;
    entry->total_bytes = stack->pending_bytes;
    entry->is_group = true;
    memcpy(entry->label, frame.label, sizeof(frame.label));

    stack->pending_count = 0u;
    stack->committed_bytes += stack->pending_bytes;
    stack->pending_bytes = 0u;
    stack->group_depth = 0u;
    stack->count += 1u;
    stack->index = stack->count;
    stack->sealed = true;

    undo_evict_oldest_(stack, 1u);
    undo_notify_(stack);
    return LNV_OK;
}

LnvResult lnv_undo_stack_abort_group(LnvUndoStack *stack)
{
    LnvResult r;
    LnvUndoGroupFrame_ frame;
    bool prev_cb;

    if (stack == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(stack->ctx);
    if (r != LNV_OK) return r;
    if (stack->in_callback || stack->group_depth == 0u) return LNV_ERR_PRECONDITION;

    frame = stack->groups[--stack->group_depth];
    while (stack->pending_count > frame.start_cmd_index) {
        uint32_t slot = stack->pending_count - 1u;
        size_t bytes = stack->pending_cmds[slot].memory_bytes;
        prev_cb = stack->in_callback;
        stack->in_callback = true;
        r = stack->pending_cmds[slot].vtbl->undo(stack->pending_cmds[slot].user);
        stack->in_callback = prev_cb;
        if (r != LNV_OK) {
            /* Disaster recovery per RFC-0028 §6.1: clear all history and mark dirty. */
            undo_clear_all_internal_(stack, false);
            undo_notify_(stack);
            return r;
        }
        undo_destroy_cmd_(stack, &stack->pending_cmds[slot]);
        stack->pending_count = slot;
        stack->pending_bytes = (stack->pending_bytes >= bytes)
                                   ? (stack->pending_bytes - bytes)
                                   : 0u;
    }

    stack->sealed = true;
    undo_notify_(stack);
    return LNV_OK;
}

void lnv_undo_stack_seal_merge(LnvUndoStack *stack)
{
    if (stack == NULL || stack->in_callback) return;
    if (lnv_context_check_thread(stack->ctx) != LNV_OK) return;
    stack->sealed = true;
}

LnvResult lnv_undo_stack_set_clean(LnvUndoStack *stack)
{
    LnvResult r;
    if (stack == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(stack->ctx);
    if (r != LNV_OK) return r;
    if (stack->in_callback || stack->group_depth > 0u) return LNV_ERR_PRECONDITION;

    stack->clean_index = (int64_t)stack->index;
    stack->sealed = true;
    undo_notify_(stack);
    return LNV_OK;
}

LnvResult lnv_undo_stack_clear(LnvUndoStack *stack)
{
    LnvResult r;
    if (stack == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(stack->ctx);
    if (r != LNV_OK) return r;
    if (stack->in_callback || stack->group_depth > 0u) return LNV_ERR_PRECONDITION;

    undo_clear_all_internal_(stack, true);
    undo_notify_(stack);
    return LNV_OK;
}

LnvResult lnv_undo_stack_state(const LnvUndoStack *stack, LnvUndoStateSnapshot *out_state)
{
    LnvResult r;
    if (out_state != NULL) memset(out_state, 0, sizeof(*out_state));
    if (stack == NULL || out_state == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(stack->ctx);
    if (r != LNV_OK) return r;

    undo_fill_snapshot_(stack, out_state);
    return LNV_OK;
}

LnvResult lnv_undo_stack_set_listener(LnvUndoStack *stack, LnvUndoListenerFn fn, void *user)
{
    LnvResult r;
    if (stack == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(stack->ctx);
    if (r != LNV_OK) return r;
    if (stack->in_callback) return LNV_ERR_PRECONDITION;

    stack->listener = fn;
    stack->listener_user = (fn != NULL) ? user : NULL;
    return LNV_OK;
}
