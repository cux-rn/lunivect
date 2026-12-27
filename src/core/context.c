/*
 * Lunivect Core - LnvContext.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/context.h"
#include "lunivect/core/diag.h"
#include "lunivect/core/thread.h"
#include "context_internal.h"

#include <stdio.h>
#include <string.h>

/* Diagnostic counters: names are written once under the mutex, then published by count (release). */
typedef struct LnvContextDiag_ {
    LnvAtomicU32 count;
    LnvDiagKind kind[LNV_DIAG_MAX_COUNTERS];
    char name[LNV_DIAG_MAX_COUNTERS][LNV_DIAG_NAME_MAX];
    LnvAtomicU64 value[LNV_DIAG_MAX_COUNTERS];
} LnvContextDiag_;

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
    LnvAtomicU32 next_id;
    const LnvJobExecutor *jobs;
    LnvJobPool *job_pool;                 /* owned pool, if any */
    LnvMutex mutex;                       /* rarely taken: counter registration */
    LnvContextDiag_ diag;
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
    LnvResult r;
    LNV_VERIFY_ARG(out_ctx != NULL);
    *out_ctx = NULL;
    if (desc != NULL) {
        /* Read only the fields the caller's header version has. */
        LNV_VERIFY_ARG(LNV_DESC_HAS(desc, LnvContextDesc, flags));
        d.allocator = desc->allocator;
        d.log = desc->log;
        d.fs = desc->fs;
        d.flags = desc->flags;
        if (LNV_DESC_HAS(desc, LnvContextDesc, jobs)) d.jobs = desc->jobs;
        if (LNV_DESC_HAS(desc, LnvContextDesc, job_threads)) d.job_threads = desc->job_threads;
    }
    LNV_VERIFY_ARG(d.allocator == NULL || (d.allocator->size >= LNV_ALLOCATOR_SIZE_1_0
                                           && d.allocator->alloc != NULL && d.allocator->realloc != NULL
                                           && d.allocator->free != NULL));
    LNV_VERIFY_ARG(d.fs == NULL || (d.fs->size >= LNV_FILE_SYSTEM_SIZE_1_0
                                    && d.fs->open_read != NULL && d.fs->read != NULL
                                    && d.fs->file_size != NULL && d.fs->close != NULL));
    LNV_VERIFY_ARG(d.log == NULL || d.log->size >= LNV_LOG_SINK_SIZE_1_0);
    LNV_VERIFY_ARG(d.jobs == NULL || (d.jobs->size >= LNV_JOB_EXECUTOR_SIZE_1_0
                                      && d.jobs->submit != NULL && d.jobs->concurrency != 0));
    LNV_VERIFY_ARG(d.job_threads <= LNV_JOB_POOL_MAX_THREADS);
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
    r = lnv_mutex_init(&ctx->mutex);
    if (r != LNV_OK) {
        lnv_free(ua, ctx, sizeof(LnvContext), LNV_ALIGNOF(LnvContext));
        return r;
    }
    if (d.flags & LNV_CONTEXT_TRACK_ALLOCATIONS) {
        r = lnv_tracking_allocator_init(&ctx->tracking, ua);
        if (r != LNV_OK) {
            lnv_mutex_destroy(&ctx->mutex);
            lnv_free(ua, ctx, sizeof(LnvContext), LNV_ALIGNOF(LnvContext));
            return r;
        }
        ctx->tracking_enabled = true;
        ctx->allocator = &ctx->tracking.iface;
    }
    if (d.jobs != NULL) {
        ctx->jobs = d.jobs;
    } else if (d.flags & LNV_CONTEXT_JOB_THREADS) {
        LnvJobPoolDesc pd = lnv_job_pool_desc_default();
        pd.allocator = ctx->allocator;
        pd.thread_count = d.job_threads;
        r = lnv_job_pool_create(&pd, &ctx->job_pool);
        if (r != LNV_OK) {
            if (ctx->tracking_enabled) lnv_tracking_allocator_destroy(&ctx->tracking);
            lnv_mutex_destroy(&ctx->mutex);
            lnv_free(ua, ctx, sizeof(LnvContext), LNV_ALIGNOF(LnvContext));
            return r;
        }
        ctx->jobs = lnv_job_pool_executor(ctx->job_pool);
    } else {
        ctx->jobs = lnv_job_inline_executor();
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
    lnv_job_pool_destroy(ctx->job_pool);   /* runs queued jobs, which may still use the context */
    ctx->job_pool = NULL;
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
    lnv_mutex_destroy(&ctx->mutex);
    ua = ctx->user_allocator;
    lnv_free(ua, ctx, sizeof(LnvContext), LNV_ALIGNOF(LnvContext));
}

const LnvAllocator *lnv_context_allocator(const LnvContext *ctx) { return ctx->allocator; }
const LnvLogSink *lnv_context_log_sink(const LnvContext *ctx) { return ctx->log; }
const LnvFileSystem *lnv_context_file_system(const LnvContext *ctx) { return ctx->fs; }
uint32_t lnv_context_flags(const LnvContext *ctx) { return ctx->flags; }
uint64_t lnv_context_owner_thread(const LnvContext *ctx) { return ctx->owner_thread; }
const LnvJobExecutor *lnv_context_jobs(const LnvContext *ctx) { return ctx->jobs; }

LnvResult lnv_context_check_thread(const LnvContext *ctx)
{
    if (!(ctx->flags & LNV_CONTEXT_CHECK_THREAD)) return LNV_OK;
    return lnv_thread_current_id() == ctx->owner_thread ? LNV_OK : LNV_ERR_WRONG_THREAD;
}

LnvResult lnv_context_failv(const LnvContext *ctx, LnvResult result, const char *fmt, va_list args)
{
    int n = -1;
    if (fmt != NULL) {
        n = vsnprintf(lnv_context_error_.message, sizeof(lnv_context_error_.message), fmt, args);
    }
    if (n < 0) lnv_context_error_.message[0] = '\0';
    lnv_context_error_.ctx = ctx;
    if (ctx != NULL) {
        lnv_log_write(ctx->log, LNV_LOG_ERROR, "core", NULL, 0, "%s: %s", lnv_result_name(result),
                      lnv_context_error_.message);
    }
    return result;
}

LnvResult lnv_context_fail(const LnvContext *ctx, LnvResult result, const char *fmt, ...)
{
    va_list args;
    LnvResult r;
    va_start(args, fmt);
    r = lnv_context_failv(ctx, result, fmt, args);
    va_end(args);
    return r;
}

void lnv_context_note_error_(const LnvContext *ctx, const char *text)
{
    (void)snprintf(lnv_context_error_.message, sizeof(lnv_context_error_.message), "%s", text);
    lnv_context_error_.ctx = ctx;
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

void lnv_context_logv(const LnvContext *ctx, LnvLogLevel level, const char *module, const char *file, int32_t line,
                      const char *fmt, va_list args)
{
    if (ctx == NULL) return;
    lnv_log_writev(ctx->log, level, module, file, line, fmt, args);
}

void lnv_context_log(const LnvContext *ctx, LnvLogLevel level, const char *module, const char *file, int32_t line,
                     const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    lnv_context_logv(ctx, level, module, file, line, fmt, args);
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

uint32_t lnv_context_next_id(LnvContext *ctx)
{
    uint32_t cur;
    if (ctx == NULL) return 0u;
    cur = lnv_atomic_load_u32(&ctx->next_id, LNV_ORDER_RELAXED);
    for (;;) {
        if (cur == UINT32_MAX) return 0u;
        if (lnv_atomic_cas_u32(&ctx->next_id, &cur, cur + 1u, LNV_ORDER_RELAXED)) {
            return cur + 1u;
        }
    }
}

/* ==== Diagnostic counters ===================================================================== */

LnvResult lnv_diag_counter_register(LnvContext *ctx, const char *name, LnvDiagKind kind, LnvDiagCounter *out_counter)
{
    LnvContextDiag_ *d;
    size_t len = 0, i;
    uint32_t count;
    LnvResult r = LNV_OK;
    LNV_VERIFY_ARG(out_counter != NULL);
    *out_counter = 0;
    LNV_VERIFY_ARG(ctx != NULL && name != NULL);
    LNV_VERIFY_ARG(kind == LNV_DIAG_CUMULATIVE || kind == LNV_DIAG_GAUGE);
    while (len < LNV_DIAG_NAME_MAX && name[len] != '\0') {
        LNV_VERIFY_ARG(name[len] > 0x20 && name[len] < 0x7F);
        ++len;
    }
    LNV_VERIFY_ARG(len != 0 && len < LNV_DIAG_NAME_MAX);
    d = &ctx->diag;
    lnv_mutex_lock(&ctx->mutex);
    count = lnv_atomic_load_u32(&d->count, LNV_ORDER_RELAXED);
    for (i = 0; i < count; ++i) {
        if (memcmp(d->name[i], name, len + 1u) == 0) {
            if (d->kind[i] == kind) *out_counter = (LnvDiagCounter)(i + 1u);
            else r = LNV_ERR_ALREADY_EXISTS;
            lnv_mutex_unlock(&ctx->mutex);
            return r;
        }
    }
    if (count >= LNV_DIAG_MAX_COUNTERS) {
        r = LNV_ERR_LIMIT_EXCEEDED;
    } else {
        memcpy(d->name[count], name, len + 1u);
        d->kind[count] = kind;
        lnv_atomic_store_u64(&d->value[count], 0, LNV_ORDER_RELAXED);
        lnv_atomic_store_u32(&d->count, count + 1u, LNV_ORDER_RELEASE);
        *out_counter = (LnvDiagCounter)(count + 1u);
    }
    lnv_mutex_unlock(&ctx->mutex);
    return r;
}

/* Valid ids are below the published count, so the slot's name and kind are initialized. */
static bool lnv_diag_valid_(const LnvContext *ctx, LnvDiagCounter counter)
{
    return counter != 0 && counter <= lnv_atomic_load_u32(&ctx->diag.count, LNV_ORDER_ACQUIRE);
}

void lnv_diag_counter_add(LnvContext *ctx, LnvDiagCounter counter, uint64_t amount)
{
    bool valid = lnv_diag_valid_(ctx, counter);
    LNV_ASSERT(valid);
    if (!valid) return;
    (void)lnv_atomic_fetch_add_u64(&ctx->diag.value[counter - 1u], amount, LNV_ORDER_RELAXED);
}

void lnv_diag_counter_set(LnvContext *ctx, LnvDiagCounter counter, uint64_t value)
{
    bool valid = lnv_diag_valid_(ctx, counter);
    LNV_ASSERT(valid);
    if (!valid) return;
    lnv_atomic_store_u64(&ctx->diag.value[counter - 1u], value, LNV_ORDER_RELAXED);
}

uint64_t lnv_diag_counter_get(const LnvContext *ctx, LnvDiagCounter counter)
{
    if (!lnv_diag_valid_(ctx, counter)) return 0;
    return lnv_atomic_load_u64(&ctx->diag.value[counter - 1u], LNV_ORDER_RELAXED);
}

size_t lnv_diag_snapshot(const LnvContext *ctx, LnvDiagSample *out, size_t capacity)
{
    uint32_t count, i;
    LNV_VERIFY_ARG_RET(ctx != NULL && (out != NULL || capacity == 0), 0);
    count = lnv_atomic_load_u32(&ctx->diag.count, LNV_ORDER_ACQUIRE);
    for (i = 0; i < count && i < capacity; ++i) {
        out[i].name = ctx->diag.name[i];
        out[i].counter = (LnvDiagCounter)(i + 1u);
        out[i].kind = ctx->diag.kind[i];
        out[i].value = lnv_atomic_load_u64(&ctx->diag.value[i], LNV_ORDER_RELAXED);
    }
    return count;
}
