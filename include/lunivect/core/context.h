/*
 * Lunivect Core - LnvContext, the root object of every Lunivect instance.
 * SPDX-License-Identifier: MIT
 *
 * No mutable global state: everything hangs off a context (ADR-0007). Several contexts may
 * coexist in one process. A context belongs to the thread that created it (owner thread);
 * functions marked [any-thread] are the exception.
 */
#ifndef LUNIVECT_CORE_CONTEXT_H
#define LUNIVECT_CORE_CONTEXT_H

#include "lunivect/core/alloc.h"
#include "lunivect/core/fs.h"
#include "lunivect/core/job.h"
#include "lunivect/core/log.h"

#include <stdarg.h>

LNV_EXTERN_C_BEGIN

typedef struct LnvContext LnvContext;

/* Context flags */
#define LNV_CONTEXT_TRACK_ALLOCATIONS 0x1u  /* wrap the allocator; report leaks on destroy */
#define LNV_CONTEXT_CHECK_THREAD 0x2u       /* owner-thread checks in API entry points (default in debug) */
#define LNV_CONTEXT_PANIC_ON_LEAK 0x4u      /* panic in lnv_context_destroy if anything leaked */
#define LNV_CONTEXT_JOB_THREADS 0x8u        /* start a worker pool when `jobs` is NULL (App sets this) */

/*
 * Descriptor. Fields may be added at the end; the library reads only the fields covered by
 * `size`, so programs compiled against an older header keep working (API conventions §2.1).
 */
typedef struct LnvContextDesc {
    uint32_t size;                    /* = sizeof(LnvContextDesc) */
    const LnvAllocator *allocator;    /* NULL = default allocator; borrowed, must outlive the context */
    const LnvLogSink *log;            /* NULL = default sink; borrowed */
    const LnvFileSystem *fs;          /* NULL = native file system; borrowed */
    uint32_t flags;
    /* Host task system; borrowed, must outlive the context. NULL = a worker pool owned by the
     * context if LNV_CONTEXT_JOB_THREADS is set, otherwise the inline executor (no threads). */
    const LnvJobExecutor *jobs;
    uint32_t job_threads;             /* worker count for the owned pool; 0 = default */
} LnvContextDesc;

#if defined(LNV_DEBUG)
#  define LNV_CONTEXT_DEFAULT_FLAGS (LNV_CONTEXT_CHECK_THREAD | LNV_CONTEXT_TRACK_ALLOCATIONS)
#else
#  define LNV_CONTEXT_DEFAULT_FLAGS 0u
#endif

/** Initialize a descriptor with defaults. */
LNV_INLINE LnvContextDesc lnv_context_desc_default(void)
{
    LnvContextDesc d;
    d.size = (uint32_t)sizeof(LnvContextDesc);
    d.allocator = NULL;
    d.log = NULL;
    d.fs = NULL;
    d.flags = LNV_CONTEXT_DEFAULT_FLAGS;
    d.jobs = NULL;
    d.job_threads = 0;
    return d;
}

/**
 * Create a context.
 * @param desc NULL = defaults.
 * @param out_ctx Receives the context; NULL on failure.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED (worker
 *         threads requested but could not be started).
 * @ownership Caller owns the context; destroy with lnv_context_destroy on the owner thread.
 * @thread any-thread (the calling thread becomes the owner)
 */
LNV_API LnvResult lnv_context_create(const LnvContextDesc *desc, LnvContext **out_ctx);

/**
 * Destroy a context. Precondition: every object created from it has been destroyed.
 * Leaks are reported through the log sink (and panic with LNV_CONTEXT_PANIC_ON_LEAK).
 * Accepts NULL.
 */
LNV_API void lnv_context_destroy(LnvContext *ctx);

/** Allocator to use for objects of this context (tracking wrapper if enabled). @thread any-thread */
LNV_API const LnvAllocator *lnv_context_allocator(const LnvContext *ctx);
LNV_API const LnvLogSink *lnv_context_log_sink(const LnvContext *ctx);
LNV_API const LnvFileSystem *lnv_context_file_system(const LnvContext *ctx);
LNV_API uint32_t lnv_context_flags(const LnvContext *ctx);
LNV_API uint64_t lnv_context_owner_thread(const LnvContext *ctx);
/** Executor for background work of this context (host, owned pool or inline). Never NULL. @thread any-thread */
LNV_API const LnvJobExecutor *lnv_context_jobs(const LnvContext *ctx);

/** @return LNV_OK on the owner thread (or when checks are disabled), LNV_ERR_WRONG_THREAD otherwise. @thread any-thread */
LNV_API LnvResult lnv_context_check_thread(const LnvContext *ctx);

/**
 * Record a detailed error message for the calling thread and return `result`, so call
 * sites can write `return lnv_context_fail(ctx, LNV_ERR_IO, "cannot open %s", path);`.
 * The message is also logged at ERROR level. @thread any-thread
 */
LNV_API LnvResult lnv_context_fail(const LnvContext *ctx, LnvResult result, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);

/** Last error message recorded on this thread for `ctx`; "" if none. Valid until the next error on this thread. @thread any-thread */
LNV_API const char *lnv_context_last_error(const LnvContext *ctx);
LNV_API void lnv_context_clear_error(const LnvContext *ctx);

/** Log through the context sink. @thread any-thread */
LNV_API void lnv_context_log(const LnvContext *ctx, LnvLogLevel level, const char *module, const char *file,
                             int32_t line, const char *fmt, ...) LNV_PRINTF_FORMAT(6, 7);

#define LNV_LOG_DEBUGF(ctx, module, ...) lnv_context_log((ctx), LNV_LOG_DEBUG, (module), __FILE__, __LINE__, __VA_ARGS__)
#define LNV_LOG_INFOF(ctx, module, ...) lnv_context_log((ctx), LNV_LOG_INFO, (module), __FILE__, __LINE__, __VA_ARGS__)
#define LNV_LOG_WARNF(ctx, module, ...) lnv_context_log((ctx), LNV_LOG_WARN, (module), __FILE__, __LINE__, __VA_ARGS__)
#define LNV_LOG_ERRORF(ctx, module, ...) lnv_context_log((ctx), LNV_LOG_ERROR, (module), __FILE__, __LINE__, __VA_ARGS__)

/**
 * Child-object accounting used by modules: register on create, unregister on destroy.
 * lnv_context_destroy reports a non-zero count as a leak. @thread any-thread
 */
LNV_API void lnv_context_object_created(LnvContext *ctx);
LNV_API void lnv_context_object_destroyed(LnvContext *ctx);
LNV_API uint64_t lnv_context_live_objects(const LnvContext *ctx);

/**
 * Allocate the next non-zero id from a per-context atomic counter: unique within `ctx`,
 * never reused while `ctx` lives.
 * @return Non-zero id, or 0 if `ctx` is NULL or the 32-bit range is exhausted
 *         (callers report LNV_ERR_LIMIT_EXCEEDED).
 * @ownership Value return.
 * @thread any-thread
 * @stability experimental
 */
LNV_API uint32_t lnv_context_next_id(LnvContext *ctx);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_CONTEXT_H */
