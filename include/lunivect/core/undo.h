/*
 * Lunivect Core - document-level undo/redo stack (RFC-0028 §6).
 * SPDX-License-Identifier: MIT
 *
 * Manages command history with ownership transfer solely on LNV_OK push,
 * coalescing across identical merge_id values, nestable transaction groups
 * with reverse-rollback on partial failure, whole-group eviction, and clean-state
 * tracking. Bound to its LnvContext's owner thread and allocator.
 * @stability experimental
 */
#ifndef LUNIVECT_CORE_UNDO_H
#define LUNIVECT_CORE_UNDO_H

#include "lunivect/core/context.h"

#include <string.h>

LNV_EXTERN_C_BEGIN

typedef struct LnvUndoStack LnvUndoStack;

#define LNV_UNDO_MAX_GROUP_DEPTH      16u
#define LNV_UNDO_MAX_LABEL_BYTES      256u
#define LNV_UNDO_DEFAULT_MAX_BYTES    (64u * 1024u * 1024u)
#define LNV_UNDO_DEFAULT_MAX_ENTRIES  4096u

typedef uint32_t LnvUndoPushFlags;
#define LNV_UNDO_PUSH_EXECUTE         0u   /* call redo() on push; if redo() fails, do not push */
#define LNV_UNDO_PUSH_ALREADY_APPLIED 0x1u /* mutation already applied; record without calling redo() */

typedef struct LnvUndoCommandVtbl {
    uint32_t size;                    /* = sizeof(LnvUndoCommandVtbl) */
    LnvResult (*redo)(void *cmd_user);
    LnvResult (*undo)(void *cmd_user);
    /* Optional: absorb `incoming_user` into `existing_user`; write updated size to `*inout_bytes`. */
    bool (*try_merge)(void *existing_user, void *incoming_user, size_t *inout_bytes);
    /* Called on eviction, redo-truncation, merge-absorb of incoming, abort, clear, destroy. */
    void (*destroy)(void *cmd_user, const LnvAllocator *allocator);
} LnvUndoCommandVtbl;

/** @thread any-thread @ownership None. @return A zeroed LnvUndoCommandVtbl with `size` set. @stability experimental */
LNV_INLINE LnvUndoCommandVtbl lnv_undo_command_vtbl_default(void)
{
    LnvUndoCommandVtbl d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

typedef struct LnvUndoCommandDesc {
    uint32_t size;                    /* = sizeof(LnvUndoCommandDesc) */
    const LnvUndoCommandVtbl *vtbl;   /* required; must outlive stack (typically static const) */
    void *cmd_user;                   /* transferred to stack ONLY on LNV_OK; caller keeps on any error */
    const char *label_utf8;           /* <= 256B UTF-8, deep-copied */
    uint64_t merge_id;                /* 0 = never merge */
    size_t memory_bytes;              /* caller-estimated payload footprint */
    LnvUndoPushFlags flags;
} LnvUndoCommandDesc;

typedef struct LnvUndoStateSnapshot {
    uint32_t size;
    uint32_t count;
    uint32_t index;                   /* next redo slot; 0 = at bottom */
    size_t used_bytes;
    bool can_undo;
    bool can_redo;
    bool is_clean;
    const char *undo_label;           /* borrowed until next stack mutation; NULL if !can_undo */
    const char *redo_label;           /* borrowed until next stack mutation; NULL if !can_redo */
} LnvUndoStateSnapshot;

/** @thread any-thread @ownership None. @return A zeroed LnvUndoStateSnapshot with `size` set. @stability experimental */
LNV_INLINE LnvUndoStateSnapshot lnv_undo_state_snapshot_default(void)
{
    LnvUndoStateSnapshot d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

typedef void (*LnvUndoListenerFn)(LnvUndoStack *stack, const LnvUndoStateSnapshot *state, void *user);

typedef struct LnvUndoStackDesc {
    uint32_t size;                    /* = sizeof(LnvUndoStackDesc) */
    size_t max_bytes;                 /* 0 = 64 MiB; minimum 4096 when non-zero */
    uint32_t max_entries;             /* 0 = 4096; minimum 1 */
} LnvUndoStackDesc;

/** Initialize an undo stack descriptor with defaults. @stability experimental */
LNV_INLINE LnvUndoStackDesc lnv_undo_stack_desc_default(void)
{
    LnvUndoStackDesc d;
    d.size = (uint32_t)sizeof(LnvUndoStackDesc);
    d.max_bytes = 0u;
    d.max_entries = 0u;
    return d;
}

/** Initialize an undo command descriptor with defaults. @stability experimental */
LNV_INLINE LnvUndoCommandDesc lnv_undo_command_desc_default(void)
{
    LnvUndoCommandDesc d;
    d.size = (uint32_t)sizeof(LnvUndoCommandDesc);
    d.vtbl = NULL;
    d.cmd_user = NULL;
    d.label_utf8 = NULL;
    d.merge_id = 0u;
    d.memory_bytes = 0u;
    d.flags = LNV_UNDO_PUSH_EXECUTE;
    return d;
}

/**
 * Create a document undo stack bound to `ctx`'s owner thread and allocator.
 * @thread owner-thread
 * @ownership Borrows `ctx` and `desc`; caller owns `*out_stack` (destroy with lnv_undo_stack_destroy).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_undo_stack_create(LnvContext *ctx, const LnvUndoStackDesc *desc,
                                                       LnvUndoStack **out_stack);

/**
 * Destroy `stack` and invoke `destroy` on every retained command. Accepts NULL.
 * @thread owner-thread
 * @ownership Consumes `stack`.
 * @return void
 * @stability experimental
 */
LNV_API void lnv_undo_stack_destroy(LnvUndoStack *stack);

/**
 * Push a command onto `stack`. Ownership of `desc->cmd_user` transfers to `stack` ONLY on `LNV_OK`;
 * on ANY error (validation, redo failure, limit exceeded, OOM, precondition), caller retains `cmd_user`.
 * @thread owner-thread
 * @ownership Borrows `stack` and `desc`; takes `desc->cmd_user` solely on LNV_OK.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, or error from `redo()`.
 * @stability experimental
 */
LNV_API LnvResult lnv_undo_stack_push(LnvUndoStack *stack, const LnvUndoCommandDesc *desc);

/**
 * Undo top command or transaction group with rollback-on-partial-failure semantics (RFC-0028 §6.1).
 * No-op returning LNV_OK when at the bottom of the stack.
 * @thread owner-thread
 * @ownership Borrows `stack`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (group open or reentrant call),
 *         LNV_ERR_WRONG_THREAD, or error from `undo()`.
 * @stability experimental
 */
LNV_API LnvResult lnv_undo_stack_undo(LnvUndoStack *stack);

/**
 * Redo next command or transaction group with rollback-on-partial-failure semantics (RFC-0028 §6.1).
 * No-op returning LNV_OK when at the top of the stack.
 * @thread owner-thread
 * @ownership Borrows `stack`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (group open or reentrant call),
 *         LNV_ERR_WRONG_THREAD, or error from `redo()`.
 * @stability experimental
 */
LNV_API LnvResult lnv_undo_stack_redo(LnvUndoStack *stack);

/**
 * Begin a transaction group (nestable up to depth LNV_UNDO_MAX_GROUP_DEPTH).
 * @thread owner-thread
 * @ownership Borrows `stack` and `label_utf8` (copied internally).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_undo_stack_begin_group(LnvUndoStack *stack, const char *label_utf8);

/**
 * Commit the innermost open transaction group. Empty group is a no-op.
 * @thread owner-thread
 * @ownership Borrows `stack`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_undo_stack_end_group(LnvUndoStack *stack);

/**
 * Abort innermost open group, undoing and destroying its commands in reverse order (RFC-0028 §6.1).
 * @thread owner-thread
 * @ownership Borrows `stack`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_WRONG_THREAD, or error from `undo()`.
 * @stability experimental
 */
LNV_API LnvResult lnv_undo_stack_abort_group(LnvUndoStack *stack);

/**
 * Prevent the next push from merging with the current top entry. Accepts NULL.
 * @thread owner-thread
 * @ownership Borrows `stack`.
 * @return void
 * @stability experimental
 */
LNV_API void lnv_undo_stack_seal_merge(LnvUndoStack *stack);

/**
 * Mark current cursor position as clean (saved). Forbidden inside an open group.
 * @thread owner-thread
 * @ownership Borrows `stack`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_undo_stack_set_clean(LnvUndoStack *stack);

/**
 * Clear all history entries and reset clean state to true. Forbidden inside an open group.
 * @thread owner-thread
 * @ownership Borrows `stack`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_undo_stack_clear(LnvUndoStack *stack);

/**
 * Snapshot current stack state into `*out_state`.
 * @thread owner-thread
 * @ownership Borrows `stack`; writes snapshot with borrowed label pointers into `*out_state`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_undo_stack_state(const LnvUndoStack *stack, LnvUndoStateSnapshot *out_state);

/**
 * Set or clear (`fn == NULL`) single change listener.
 * @thread owner-thread
 * @ownership Borrows `stack` and `user` (must remain valid while registered).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_undo_stack_set_listener(LnvUndoStack *stack, LnvUndoListenerFn fn, void *user);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_UNDO_H */
