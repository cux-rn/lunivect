/*
 * Lunivect Core - LnvUndoStack unit tests (RFC-0028 §6).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"

#include <stdlib.h>
#include <string.h>

typedef struct AddCmd_ {
    int *doc;
    int delta;
    int redo_calls;
    int undo_calls;
    int destroy_calls;
    bool fail_redo;
    bool fail_undo;
    bool fail_redo_on_second;
    bool fail_undo_on_second;
    bool allow_merge;
    int *destroyed_total;
    LnvUndoStack *reenter_stack;
    LnvResult reenter_res;
} AddCmd_;

static LnvResult add_redo_(void *user)
{
    AddCmd_ *c = (AddCmd_ *)user;
    c->redo_calls += 1;
    if (c->reenter_stack != NULL) {
        c->reenter_res = lnv_undo_stack_clear(c->reenter_stack);
    }
    if (c->fail_redo || (c->fail_redo_on_second && c->redo_calls >= 2)) {
        return LNV_ERR_IO;
    }
    *c->doc += c->delta;
    return LNV_OK;
}

static LnvResult add_undo_(void *user)
{
    AddCmd_ *c = (AddCmd_ *)user;
    c->undo_calls += 1;
    if (c->fail_undo || (c->fail_undo_on_second && c->undo_calls >= 2)) {
        return LNV_ERR_IO;
    }
    *c->doc -= c->delta;
    return LNV_OK;
}

static bool add_try_merge_(void *existing_user, void *incoming_user, size_t *inout_bytes)
{
    AddCmd_ *e = (AddCmd_ *)existing_user;
    AddCmd_ *in = (AddCmd_ *)incoming_user;
    if (!e->allow_merge || !in->allow_merge) return false;
    e->delta += in->delta;
    *inout_bytes += 16u;
    return true;
}

static void add_destroy_(void *user, const LnvAllocator *alloc)
{
    AddCmd_ *c = (AddCmd_ *)user;
    (void)alloc;
    c->destroy_calls += 1;
    if (c->destroyed_total != NULL) {
        *c->destroyed_total += 1;
    }
}

static const LnvUndoCommandVtbl g_add_vtbl_ = {
    (uint32_t)sizeof(LnvUndoCommandVtbl),
    add_redo_,
    add_undo_,
    add_try_merge_,
    add_destroy_,
};

static const LnvUndoCommandVtbl g_add_vtbl_alt_ = {
    (uint32_t)sizeof(LnvUndoCommandVtbl),
    add_redo_,
    add_undo_,
    add_try_merge_,
    add_destroy_,
};

static void init_add_cmd_(AddCmd_ *c, int *doc, int delta, int *destroyed_total)
{
    memset(c, 0, sizeof(*c));
    c->doc = doc;
    c->delta = delta;
    c->allow_merge = true;
    c->destroyed_total = destroyed_total;
}

typedef struct FailAllocState_ {
    const LnvAllocator *base;
    bool fail_next;
} FailAllocState_;

static void *fail_alloc_(void *user, size_t size, size_t align)
{
    FailAllocState_ *s = (FailAllocState_ *)user;
    if (s->fail_next) {
        s->fail_next = false;
        return NULL;
    }
    return s->base->alloc(s->base->user, size, align);
}

static void *fail_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    FailAllocState_ *s = (FailAllocState_ *)user;
    if (s->fail_next) {
        s->fail_next = false;
        return NULL;
    }
    return s->base->realloc(s->base->user, ptr, old_size, new_size, align);
}

static void fail_free_(void *user, void *ptr, size_t size, size_t align)
{
    FailAllocState_ *s = (FailAllocState_ *)user;
    s->base->free(s->base->user, ptr, size, align);
}

typedef struct ListenerState_ {
    uint32_t calls;
    LnvUndoStateSnapshot last;
    bool reenter_attempted;
    LnvResult reenter_res;
} ListenerState_;

static void test_listener_(LnvUndoStack *stack, const LnvUndoStateSnapshot *state, void *user)
{
    ListenerState_ *ls = (ListenerState_ *)user;
    ls->calls += 1u;
    ls->last = *state;
    if (!ls->reenter_attempted) {
        ls->reenter_attempted = true;
        ls->reenter_res = lnv_undo_stack_undo(stack);
    }
}

typedef struct ThreadArg_ {
    LnvUndoStack *stack;
    LnvResult res_push;
    LnvResult res_undo;
    LnvResult res_state;
} ThreadArg_;

static void wrong_thread_fn_(void *user)
{
    ThreadArg_ *a = (ThreadArg_ *)user;
    LnvUndoCommandDesc cd = lnv_undo_command_desc_default();
    LnvUndoStateSnapshot snap;
    cd.vtbl = &g_add_vtbl_;
    a->res_push = lnv_undo_stack_push(a->stack, &cd);
    a->res_undo = lnv_undo_stack_undo(a->stack);
    a->res_state = lnv_undo_stack_state(a->stack, &snap);
}

static LnvContext *make_tracked_ctx_(LnvTrackingAllocator *ta)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvResult r = lnv_tracking_allocator_init(ta, lnv_default_allocator());
    if (r != LNV_OK) return NULL;
    cd.allocator = &ta->iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD | LNV_CONTEXT_TRACK_ALLOCATIONS;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) {
        lnv_tracking_allocator_destroy(ta);
        return NULL;
    }
    return ctx;
}

static void destroy_tracked_ctx_(LnvContext *ctx, LnvTrackingAllocator *ta)
{
    LnvAllocStats st;
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(ta, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(ta);
}

static void test_ownership_validation_and_thread_checks(void)
{
    LnvTrackingAllocator ta;
    LnvContext *ctx = make_tracked_ctx_(&ta);
    LnvUndoStack *stack = NULL;
    LnvUndoStackDesc sd = lnv_undo_stack_desc_default();
    LnvUndoCommandDesc cd;
    LnvUndoStateSnapshot snap;
    AddCmd_ c;
    int doc = 0, destroyed = 0;
    char long_label[LNV_UNDO_MAX_LABEL_BYTES + 4u];
    LnvThread *thr = NULL;
    ThreadArg_ targ;

    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK_EQ_INT(lnv_undo_stack_create(NULL, NULL, &stack), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_undo_stack_create(ctx, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);

    sd.max_bytes = 1024u; /* below minimum 4096 */
    LNV_CHECK_EQ_INT(lnv_undo_stack_create(ctx, &sd, &stack), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(stack == NULL);

    sd = lnv_undo_stack_desc_default();
    sd.max_bytes = 4096u;
    LNV_CHECK_OK(lnv_undo_stack_create(ctx, &sd, &stack));
    LNV_REQUIRE(stack != NULL);

    /* Wrong-thread rejection. */
    memset(&targ, 0, sizeof(targ));
    targ.stack = stack;
    LNV_CHECK_OK(lnv_thread_create(lnv_default_allocator(), wrong_thread_fn_, &targ, "undo_wt", &thr));
    lnv_thread_join(thr);
    LNV_CHECK_EQ_INT(targ.res_push, LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(targ.res_undo, LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(targ.res_state, LNV_ERR_WRONG_THREAD);

    /* Redo failure keeps cmd_user with caller (destroy NOT invoked). */
    init_add_cmd_(&c, &doc, 5, &destroyed);
    c.fail_redo = true;
    cd = lnv_undo_command_desc_default();
    cd.vtbl = &g_add_vtbl_;
    cd.cmd_user = &c;
    cd.label_utf8 = "fail";
    LNV_CHECK_EQ_INT(lnv_undo_stack_push(stack, &cd), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(c.destroy_calls, 0);
    LNV_CHECK_EQ_INT(doc, 0);

    /* Label > 256B keeps cmd_user with caller. */
    memset(long_label, 'x', sizeof(long_label) - 1u);
    long_label[sizeof(long_label) - 1u] = '\0';
    init_add_cmd_(&c, &doc, 5, &destroyed);
    cd.cmd_user = &c;
    cd.label_utf8 = long_label;
    LNV_CHECK_EQ_INT(lnv_undo_stack_push(stack, &cd), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(c.redo_calls, 0);
    LNV_CHECK_EQ_INT(c.destroy_calls, 0);

    /* memory_bytes > max_bytes keeps cmd_user with caller. */
    cd.label_utf8 = "big";
    cd.memory_bytes = 5000u;
    LNV_CHECK_EQ_INT(lnv_undo_stack_push(stack, &cd), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(c.redo_calls, 0);
    LNV_CHECK_EQ_INT(c.destroy_calls, 0);

    /* Reentrancy inside redo() is rejected. */
    init_add_cmd_(&c, &doc, 3, &destroyed);
    c.reenter_stack = stack;
    cd.cmd_user = &c;
    cd.label_utf8 = "reenter";
    cd.memory_bytes = 32u;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_EQ_INT(c.reenter_res, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(doc, 3);

    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK_EQ_U64(snap.count, 1u);
    LNV_CHECK_EQ_U64(snap.index, 1u);
    LNV_CHECK(snap.can_undo);
    LNV_CHECK(!snap.can_redo);
    LNV_CHECK(!snap.is_clean);
    LNV_CHECK(snap.undo_label != NULL && strcmp(snap.undo_label, "reenter") == 0);
    LNV_CHECK(snap.redo_label == NULL);

    lnv_undo_stack_destroy(stack);
    LNV_CHECK_EQ_INT(destroyed, 1);
    lnv_undo_stack_destroy(NULL);
    destroy_tracked_ctx_(ctx, &ta);
}

static void test_merge_clean_seal_and_oom_atomicity(void)
{
    FailAllocState_ fas;
    LnvAllocator fa;
    LnvContextDesc cd_ctx = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUndoStack *stack = NULL;
    LnvUndoCommandDesc cd;
    LnvUndoStateSnapshot snap;
    AddCmd_ c1, c2, c3, c4, c5, c6, c7;
    ListenerState_ ls;
    int doc = 0, destroyed = 0;

    fas.base = lnv_default_allocator();
    fas.fail_next = false;
    fa = lnv_allocator_init();
    fa.alloc = fail_alloc_;
    fa.realloc = fail_realloc_;
    fa.free = fail_free_;
    fa.user = &fas;
    cd_ctx.allocator = &fa;
    LNV_REQUIRE(lnv_context_create(&cd_ctx, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_undo_stack_create(ctx, NULL, &stack) == LNV_OK);

    memset(&ls, 0, sizeof(ls));
    LNV_CHECK_OK(lnv_undo_stack_set_listener(stack, test_listener_, &ls));

    init_add_cmd_(&c1, &doc, 2, &destroyed);
    init_add_cmd_(&c2, &doc, 3, &destroyed);
    init_add_cmd_(&c3, &doc, 7, &destroyed);
    init_add_cmd_(&c4, &doc, 11, &destroyed);
    init_add_cmd_(&c5, &doc, 13, &destroyed);
    init_add_cmd_(&c6, &doc, 17, &destroyed);
    init_add_cmd_(&c7, &doc, 99, &destroyed);

    cd = lnv_undo_command_desc_default();
    cd.vtbl = &g_add_vtbl_;
    cd.merge_id = 42u;
    cd.memory_bytes = 64u;
    cd.label_utf8 = "typing";
    cd.cmd_user = &c1;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK(ls.reenter_attempted);
    LNV_CHECK_EQ_INT(ls.reenter_res, LNV_ERR_PRECONDITION);

    /* Same merge_id + vtbl merges c2 into c1 and destroys c2. */
    cd.cmd_user = &c2;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_EQ_INT(c2.destroy_calls, 1);
    LNV_CHECK_EQ_INT(doc, 5);
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK_EQ_U64(snap.count, 1u);
    LNV_CHECK_EQ_U64(snap.used_bytes, 80u);

    /* Different vtbl with same merge_id must NOT merge. */
    cd.vtbl = &g_add_vtbl_alt_;
    cd.cmd_user = &c3;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_EQ_INT(c3.destroy_calls, 0);
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK_EQ_U64(snap.count, 2u);

    /* set_clean prevents merging across the saved point. */
    LNV_CHECK_OK(lnv_undo_stack_set_clean(stack));
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK(snap.is_clean);

    cd.cmd_user = &c4;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK_EQ_U64(snap.count, 3u);
    LNV_CHECK(!snap.is_clean);

    /* Undo c4 -> back at clean; push c6 with declined merge + OOM preserves redo branch (c4). */
    LNV_CHECK_OK(lnv_undo_stack_undo(stack));
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK(snap.is_clean);
    c6.allow_merge = false;
    /* Note: clean mark already blocks merge, so test decline + OOM on index 2 after pushing c6?
     * First undo once more to index 1 where clean is at index 2 (in redo branch). */
    LNV_CHECK_OK(lnv_undo_stack_undo(stack));
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK(!snap.is_clean);

    /* Seal merge + push from index 1 truncates clean mark at index 2 -> permanently dirty. */
    lnv_undo_stack_seal_merge(stack);
    cd.flags = LNV_UNDO_PUSH_ALREADY_APPLIED;
    cd.cmd_user = &c5;
    cd.label_utf8 = "branch";
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_EQ_INT(c5.redo_calls, 0);
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK(!snap.is_clean);
    LNV_CHECK_EQ_U64(snap.count, 2u);
    LNV_CHECK_OK(lnv_undo_stack_undo(stack));
    LNV_CHECK_OK(lnv_undo_stack_redo(stack));
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK(!snap.is_clean);

    /* Push c6 (unsealed same merge_id+vtbl, declines merge) with OOM when index < count:
     * redo branch stays intact and c6 stays owned by caller. */
    {
        int doc_before;
        /* Push c6 normally after setting up an unmerged redo slot: push c6 (unsealed, allow_merge=true),
         * then push c7 (same vtbl+merge_id, allow_merge=false) with OOM! */
        cd.vtbl = &g_add_vtbl_;
        cd.merge_id = 99u;
        cd.flags = LNV_UNDO_PUSH_EXECUTE;
        cd.cmd_user = &c6;
        cd.label_utf8 = "m_base";
        LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
        LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
        LNV_CHECK_EQ_U64(snap.count, 3u);
        LNV_CHECK_EQ_U64(snap.index, 3u);

        doc_before = doc;
        c7.allow_merge = false;
        fas.fail_next = true;
        cd.cmd_user = &c7;
        cd.label_utf8 = "m_decline_oom";
        LNV_CHECK_EQ_INT(lnv_undo_stack_push(stack, &cd), LNV_ERR_OUT_OF_MEMORY);
        /* Note: c7 redo ran once, then try_merge declined, then single_buf OOM rolled back c7 undo. */
        LNV_CHECK_EQ_INT(c7.redo_calls, 1);
        LNV_CHECK_EQ_INT(c7.undo_calls, 1);
        LNV_CHECK_EQ_INT(c7.destroy_calls, 0);
        LNV_CHECK_EQ_INT(doc, doc_before);
        LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
        LNV_CHECK_EQ_U64(snap.count, 3u);
        LNV_CHECK_EQ_U64(snap.index, 3u);
    }

    /* OOM on normal non-merge push with index < count preserves redo branch. */
    {
        AddCmd_ c8;
        int doc_before;
        LNV_CHECK_OK(lnv_undo_stack_undo(stack));
        doc_before = doc;
        init_add_cmd_(&c8, &doc, 55, &destroyed);
        fas.fail_next = true;
        cd.merge_id = 0u;
        cd.cmd_user = &c8;
        cd.label_utf8 = "oom_redo_keep";
        LNV_CHECK_EQ_INT(lnv_undo_stack_push(stack, &cd), LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_EQ_INT(c8.redo_calls, 0);
        LNV_CHECK_EQ_INT(c8.destroy_calls, 0);
        LNV_CHECK_EQ_INT(doc, doc_before);
        LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
        LNV_CHECK_EQ_U64(snap.count, 3u);
        LNV_CHECK_EQ_U64(snap.index, 2u);
    }

    /* Empty undo/redo are harmless no-ops. */
    LNV_CHECK_OK(lnv_undo_stack_clear(stack));
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK(snap.is_clean);
    LNV_CHECK_OK(lnv_undo_stack_undo(stack));
    LNV_CHECK_OK(lnv_undo_stack_redo(stack));

    lnv_undo_stack_destroy(stack);
    lnv_context_destroy(ctx);
}

static void test_groups_nested_abort_and_partial_failure_recovery(void)
{
    LnvTrackingAllocator ta;
    LnvContext *ctx = make_tracked_ctx_(&ta);
    LnvUndoStack *stack = NULL;
    LnvUndoCommandDesc cd = lnv_undo_command_desc_default();
    LnvUndoStateSnapshot snap;
    AddCmd_ c1, c2, c3, c4;
    int doc = 0, destroyed = 0;
    uint32_t d;

    LNV_REQUIRE(ctx != NULL);
    LNV_REQUIRE(lnv_undo_stack_create(ctx, NULL, &stack) == LNV_OK);
    cd.vtbl = &g_add_vtbl_;

    /* Nesting limit = 16; 17th returns LIMIT_EXCEEDED. */
    for (d = 0u; d < LNV_UNDO_MAX_GROUP_DEPTH; ++d) {
        LNV_CHECK_OK(lnv_undo_stack_begin_group(stack, "lvl"));
    }
    LNV_CHECK_EQ_INT(lnv_undo_stack_begin_group(stack, "too_deep"), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_undo_stack_undo(stack), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_undo_stack_redo(stack), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_undo_stack_set_clean(stack), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_undo_stack_clear(stack), LNV_ERR_PRECONDITION);
    for (d = 0u; d < LNV_UNDO_MAX_GROUP_DEPTH; ++d) {
        LNV_CHECK_OK(lnv_undo_stack_end_group(stack));
    }
    LNV_CHECK_EQ_INT(lnv_undo_stack_end_group(stack), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_undo_stack_abort_group(stack), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK_EQ_U64(snap.count, 0u);

    /* Nested abort undoes only inner commands. */
    init_add_cmd_(&c1, &doc, 10, &destroyed);
    init_add_cmd_(&c2, &doc, 20, &destroyed);
    LNV_CHECK_OK(lnv_undo_stack_begin_group(stack, "outer"));
    cd.cmd_user = &c1;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_OK(lnv_undo_stack_begin_group(stack, "inner"));
    cd.cmd_user = &c2;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_EQ_INT(doc, 30);
    LNV_CHECK_OK(lnv_undo_stack_abort_group(stack));
    LNV_CHECK_EQ_INT(doc, 10);
    LNV_CHECK_EQ_INT(c2.destroy_calls, 1);

    /* Partial failure on group undo rolls back already-undone commands. */
    init_add_cmd_(&c3, &doc, 5, &destroyed);
    init_add_cmd_(&c4, &doc, 7, &destroyed);
    cd.cmd_user = &c3;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    cd.cmd_user = &c4;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_OK(lnv_undo_stack_end_group(stack));
    LNV_CHECK_EQ_INT(doc, 22);
    LNV_CHECK_OK(lnv_undo_stack_set_clean(stack));

    c3.fail_undo = true;
    LNV_CHECK_EQ_INT(lnv_undo_stack_undo(stack), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(doc, 22);
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK_EQ_U64(snap.index, 1u);
    LNV_CHECK(snap.is_clean);

    /* Disaster recovery: undo fails AND rollback redo fails -> wipe all history and mark dirty. */
    c4.fail_redo_on_second = true;
    LNV_CHECK_EQ_INT(lnv_undo_stack_undo(stack), LNV_ERR_IO);
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK_EQ_U64(snap.count, 0u);
    LNV_CHECK_EQ_U64(snap.index, 0u);
    LNV_CHECK(!snap.is_clean);

    /* Redo partial failure & disaster recovery. */
    doc = 0;
    destroyed = 0;
    init_add_cmd_(&c1, &doc, 1, &destroyed);
    init_add_cmd_(&c2, &doc, 2, &destroyed);
    LNV_CHECK_OK(lnv_undo_stack_begin_group(stack, "rg"));
    cd.cmd_user = &c1;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    cd.cmd_user = &c2;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_OK(lnv_undo_stack_end_group(stack));
    LNV_CHECK_OK(lnv_undo_stack_undo(stack));
    LNV_CHECK_EQ_INT(doc, 0);

    c2.fail_redo = true;
    LNV_CHECK_EQ_INT(lnv_undo_stack_redo(stack), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(doc, 0);
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK_EQ_U64(snap.index, 0u);
    LNV_CHECK_EQ_U64(snap.count, 1u);

    c1.fail_undo_on_second = true;
    LNV_CHECK_EQ_INT(lnv_undo_stack_redo(stack), LNV_ERR_IO);
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK_EQ_U64(snap.count, 0u);
    LNV_CHECK(!snap.is_clean);

    /* abort_group failure triggers disaster recovery. */
    LNV_CHECK_OK(lnv_undo_stack_set_clean(stack));
    init_add_cmd_(&c3, &doc, 3, &destroyed);
    c3.fail_undo = true;
    LNV_CHECK_OK(lnv_undo_stack_begin_group(stack, "ab"));
    cd.cmd_user = &c3;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_EQ_INT(lnv_undo_stack_abort_group(stack), LNV_ERR_IO);
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK_EQ_U64(snap.count, 0u);
    LNV_CHECK(!snap.is_clean);

    lnv_undo_stack_destroy(stack);
    destroy_tracked_ctx_(ctx, &ta);
}

static void test_whole_group_eviction_and_clean_eviction(void)
{
    LnvTrackingAllocator ta;
    LnvContext *ctx = make_tracked_ctx_(&ta);
    LnvUndoStack *stack = NULL;
    LnvUndoStackDesc sd = lnv_undo_stack_desc_default();
    LnvUndoCommandDesc cd = lnv_undo_command_desc_default();
    LnvUndoStateSnapshot snap;
    AddCmd_ c1, c2, c3, c4;
    int doc = 0, destroyed = 0;

    LNV_REQUIRE(ctx != NULL);
    sd.max_bytes = 4096u;
    sd.max_entries = 2u;
    LNV_REQUIRE(lnv_undo_stack_create(ctx, &sd, &stack) == LNV_OK);
    cd.vtbl = &g_add_vtbl_;

    /* Group 1 has 2 commands occupying 3000 bytes; marked clean. */
    init_add_cmd_(&c1, &doc, 1, &destroyed);
    init_add_cmd_(&c2, &doc, 2, &destroyed);
    LNV_CHECK_OK(lnv_undo_stack_begin_group(stack, "g1"));
    cd.cmd_user = &c1;
    cd.memory_bytes = 1500u;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    cd.cmd_user = &c2;
    cd.memory_bytes = 1500u;
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_OK(lnv_undo_stack_end_group(stack));
    LNV_CHECK_OK(lnv_undo_stack_set_clean(stack));

    /* Push 2000-byte entry -> whole g1 (both c1 and c2) must be evicted.
     * Saved state (after g1) is still reachable by undoing e2 -> clean_index shifts 1 -> 0! */
    init_add_cmd_(&c3, &doc, 3, &destroyed);
    cd.cmd_user = &c3;
    cd.memory_bytes = 2000u;
    cd.label_utf8 = "e2";
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_EQ_INT(c1.destroy_calls, 1);
    LNV_CHECK_EQ_INT(c2.destroy_calls, 1);
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK_EQ_U64(snap.count, 1u);
    LNV_CHECK_EQ_U64(snap.used_bytes, 2000u);
    LNV_CHECK(!snap.is_clean);
    LNV_CHECK_OK(lnv_undo_stack_undo(stack));
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK(snap.is_clean);

    /* Now save at index 0 (before e2), push e2+e3+e4 until e2 is evicted -> clean mark at 0 is lost permanently! */
    LNV_CHECK_OK(lnv_undo_stack_redo(stack));
    init_add_cmd_(&c4, &doc, 4, &destroyed);
    cd.cmd_user = &c4;
    cd.memory_bytes = 100u;
    cd.label_utf8 = "e3";
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK_EQ_U64(snap.count, 2u);

    init_add_cmd_(&c1, &doc, 5, &destroyed);
    cd.cmd_user = &c1;
    cd.memory_bytes = 100u;
    cd.label_utf8 = "e4";
    LNV_CHECK_OK(lnv_undo_stack_push(stack, &cd));
    LNV_CHECK_EQ_INT(c3.destroy_calls, 1);
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK_EQ_U64(snap.count, 2u);
    LNV_CHECK(!snap.is_clean);
    LNV_CHECK_OK(lnv_undo_stack_undo(stack));
    LNV_CHECK_OK(lnv_undo_stack_undo(stack));
    LNV_CHECK_OK(lnv_undo_stack_state(stack, &snap));
    LNV_CHECK(!snap.is_clean); /* evicted clean mark stays dirty permanently */

    lnv_undo_stack_destroy(stack);
    LNV_CHECK_EQ_INT(destroyed, 5);
    destroy_tracked_ctx_(ctx, &ta);
}

LNV_TEST_SUITE(undo) = {
    {"undo.ownership_validation_and_thread_checks", test_ownership_validation_and_thread_checks},
    {"undo.merge_clean_seal_and_oom_atomicity", test_merge_clean_seal_and_oom_atomicity},
    {"undo.groups_nested_abort_and_partial_failure_recovery",
     test_groups_nested_abort_and_partial_failure_recovery},
    {"undo.whole_group_eviction_and_clean_eviction", test_whole_group_eviction_and_clean_eviction},
};
LNV_TEST_SUITE_COUNT(undo);
