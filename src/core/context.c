/*
 * Lunivect Core - LnvContext.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/context.h"
#include "lunivect/core/thread.h"

#include <stdio.h>
#include <string.h>

struct LnvContext {
    const LnvAllocator *user_allocator;   /* allocator the context itself lives in */
    const LnvAllocator *allocator;        /* allocator handed out to modules */
    LnvTrackingAllocator tracking;
    bool tracking_enabled;
    const LnvLogSink *log;
    const LnvFileSystem *fs;
    uint32_t flags;
    uint64_t owner_thread;
    LnvAtomicU64 live_objects;
};

/* Per-thread last error. One slot per thread: the most recent error of whichever context. */
#define LNV_CONTEXT_ERROR_MAX 512u
typedef struct LnvContextErrorSlot_ {
    const LnvContext *ctx;
    char message[LNV_CONTEXT_ERROR_MAX];
} LnvContextErrorSlot_;
static LNV_THREAD_LOCAL LnvContextErrorSlot_ lnv_context_error_;

LnvResult lnv_context_create(const LnvContextDesc *desc, LnvContext **out_ctx)
{
    LnvContextDesc d = lnv_context_desc_default();
    const LnvAllocator *ua;
    LnvContext *ctx;
    LNV_VERIFY_ARG(out_ctx != NULL);
    *out_ctx = NULL;
    if (desc != NULL) {
        LNV_VERIFY_ARG(desc->size >= sizeof(LnvContextDesc));
        d = *desc;
    }
    ua = d.allocator != NULL ? d.allocator : lnv_default_allocator();
    ctx = (LnvContext *)lnv_alloc(ua, sizeof(LnvContext), LNV_ALIGNOF(LnvContext));
    if (ctx == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(ctx, 0, sizeof(*ctx));
    ctx->user_allocator = ua;
    ctx->allocator = ua;
    ctx->log = d.log != NULL ? d.log : lnv_log_default_sink();
    ctx->fs = d.fs != NULL ? d.fs : lnv_native_file_system();
    ctx->flags = d.flags;
    ctx->owner_thread = lnv_thread_current_id();
    if (d.flags & LNV_CONTEXT_TRACK_ALLOCATIONS) {
        LnvResult r = lnv_tracking_allocator_init(&ctx->tracking, ua);
        if (r != LNV_OK) {
            lnv_free(ua, ctx, sizeof(LnvContext), LNV_ALIGNOF(LnvContext));
            return r;
        }
        ctx->tracking_enabled = true;
        ctx->allocator = &ctx->tracking.iface;
    }
    *out_ctx = ctx;
    return LNV_OK;
}

typedef struct LnvContextLeakReport_ {
    const LnvContext *ctx;
    uint64_t shown;
} LnvContextLeakReport_;

static void lnv_context_report_leak_(void *user, const void *ptr, size_t size, uint64_t sequence)
{
    LnvContextLeakReport_ *rep = (LnvContextLeakReport_ *)user;
    if (rep->shown++ < 16u) {
        lnv_log_write(rep->ctx->log, LNV_LOG_ERROR, "core", NULL, 0, "leaked block #%llu: %zu bytes at %p",
                      (unsigned long long)sequence, size, ptr);
    }
}

void lnv_context_destroy(LnvContext *ctx)
{
    uint64_t live_objects, leaked_blocks = 0;
    const LnvAllocator *ua;
    if (ctx == NULL) return;
    live_objects = lnv_atomic_load_u64(&ctx->live_objects, LNV_ORDER_ACQUIRE);
    if (live_objects != 0) {
        lnv_log_write(ctx->log, LNV_LOG_ERROR, "core", __FILE__, __LINE__,
                      "context destroyed with %llu live objects", (unsigned long long)live_objects);
    }
    if (ctx->tracking_enabled) {
        LnvContextLeakReport_ rep;
        rep.ctx = ctx;
        rep.shown = 0;
        leaked_blocks = lnv_tracking_allocator_report(&ctx->tracking, lnv_context_report_leak_, &rep);
        if (leaked_blocks != 0) {
            lnv_log_write(ctx->log, LNV_LOG_ERROR, "core", __FILE__, __LINE__,
                          "context destroyed with %llu leaked allocations", (unsigned long long)leaked_blocks);
        }
        lnv_tracking_allocator_destroy(&ctx->tracking);
    }
    if ((ctx->flags & LNV_CONTEXT_PANIC_ON_LEAK) && (live_objects != 0 || leaked_blocks != 0)) {
        LNV_PANIC("lnv_context_destroy: leaks detected");
    }
    if (lnv_context_error_.ctx == ctx) lnv_context_error_.ctx = NULL;
    ua = ctx->user_allocator;
    lnv_free(ua, ctx, sizeof(LnvContext), LNV_ALIGNOF(LnvContext));
}

const LnvAllocator *lnv_context_allocator(const LnvContext *ctx) { return ctx->allocator; }
const LnvLogSink *lnv_context_log_sink(const LnvContext *ctx) { return ctx->log; }
const LnvFileSystem *lnv_context_file_system(const LnvContext *ctx) { return ctx->fs; }
uint32_t lnv_context_flags(const LnvContext *ctx) { return ctx->flags; }
uint64_t lnv_context_owner_thread(const LnvContext *ctx) { return ctx->owner_thread; }

LnvResult lnv_context_check_thread(const LnvContext *ctx)
{
    if (!(ctx->flags & LNV_CONTEXT_CHECK_THREAD)) return LNV_OK;
    return lnv_thread_current_id() == ctx->owner_thread ? LNV_OK : LNV_ERR_WRONG_THREAD;
}

LnvResult lnv_context_fail(const LnvContext *ctx, LnvResult result, const char *fmt, ...)
{
    va_list args;
    int n;
    n = -1;
    if (fmt != NULL) {
        va_start(args, fmt);
        n = vsnprintf(lnv_context_error_.message, sizeof(lnv_context_error_.message), fmt, args);
        va_end(args);
    }
    if (n < 0) lnv_context_error_.message[0] = '\0';
    lnv_context_error_.ctx = ctx;
    if (ctx != NULL) {
        lnv_log_write(ctx->log, LNV_LOG_ERROR, "core", NULL, 0, "%s: %s", lnv_result_name(result),
                      lnv_context_error_.message);
    }
    return result;
}

const char *lnv_context_last_error(const LnvContext *ctx)
{
    return (ctx != NULL && lnv_context_error_.ctx == ctx) ? lnv_context_error_.message : "";
}

void lnv_context_clear_error(const LnvContext *ctx)
{
    if (lnv_context_error_.ctx == ctx) {
        lnv_context_error_.ctx = NULL;
        lnv_context_error_.message[0] = '\0';
    }
}

void lnv_context_log(const LnvContext *ctx, LnvLogLevel level, const char *module, const char *file, int32_t line,
                     const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    lnv_log_writev(ctx->log, level, module, file, line, fmt, args);
    va_end(args);
}

void lnv_context_object_created(LnvContext *ctx)
{
    (void)lnv_atomic_fetch_add_u64(&ctx->live_objects, 1u, LNV_ORDER_RELAXED);
}

void lnv_context_object_destroyed(LnvContext *ctx)
{
    uint64_t prev = lnv_atomic_fetch_sub_u64(&ctx->live_objects, 1u, LNV_ORDER_RELAXED);
    LNV_ASSERT(prev != 0);
    LNV_UNUSED(prev);
}

uint64_t lnv_context_live_objects(const LnvContext *ctx)
{
    return lnv_atomic_load_u64(&ctx->live_objects, LNV_ORDER_ACQUIRE);
}
